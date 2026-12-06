#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "py32f0xx.h"

#include "audio.h"
#include "board.h"
#include "cw/cw_decoder.h"
#include "cw/cw_keyer.h"
#include "cw/cw_rf.h"
#include "cw/cw_storage.h"
#include "cw/morse_tables.h"
#include "driver/backlight.h"
#include "driver/bk4819.h"
#include "driver/gpio.h"
#include "driver/keyboard.h"
#include "driver/mb_flash.h"
#include "driver/py25q16.h"
#include "driver/st7565.h"
#include "driver/system.h"
#include "driver/systick.h"
#include "driver/vcp.h"
#include "external/printf/printf.h"
#include "functions.h"
#include "fw_assets.h"
#include "helper/battery.h"
#include "helper/boot.h"
#include "misc.h"
#include "scheduler.h"
#include "settings.h"
#include "trainer/cw_corpora.h"
#include "trainer/morse_player.h"
#include "trainer/morse_trainer.h"
#include "trainer/qso_bot.h"
#include "ui/helper.h"
#include "ui/multiboot.h"
#include "ui/ui.h"
#include "ui/ui_menu.h"
#include "ui/ui_trainer.h"
#include "ui/ui_trx.h"
#include "usb/usb_proto.h"

DriverEepromShim_t gEeprom;
FUNCTION_Type_t    gCurrentFunction = FUNCTION_FOREGROUND;

void _putchar(char c)
{
    (void)c;
}

static uint32_t s_rx_poll_ms   = 0u;
static uint32_t s_rx_ui_ms     = 0u;
static bool     s_rx_armed     = false;
static uint8_t  s_rx_last_len  = 0u;

/* ---- Apply current CW RX settings to BK4829 ----------------------------- */
static void radio_enter_cw_rx(void)
{
    gCurrentFunction   = FUNCTION_FOREGROUND;
    gTrxState.in_tx    = false;
    gTrxState.rx_open  = (gCwCfg.squelch == 0u);
    s_rx_armed         = false;
    CW_DecResetRxBaseline(&gTrxState.dec);
    CW_RF_EnterRx(gCwCfg.freq_10hz,
                  gCwCfg.rit_en ? gCwCfg.rit_10hz : 0,
                  gCwCfg.pitch_hz,
                  gCwCfg.squelch,
                  gCwCfg.agc_mode,
                  gCwCfg.xtal_cal);
    gUpdateDisplay = true;
}

/* ---- Brief zero-RF Spot Tone to zero-beat an incoming station ----------- */
static void run_spot_tone(void)
{
    cw_rf_sess_t sess;
    gTrxState.spot_active = true;
    UI_RenderActive();
    CW_RF_LocalBegin(&sess, gCwCfg.sidetone_vol, false);
    CW_RF_LocalToneSet(&sess, gCwCfg.pitch_hz);
    const uint32_t until = SCHEDULER_NowMs() + 1800u;
    uint32_t last_chk = SCHEDULER_NowMs();
    while ((int32_t)(SCHEDULER_NowMs() - until) < 0) {
        CW_RF_LocalService(&sess);
        if ((SCHEDULER_NowMs() - last_chk) >= 10u) {
            last_chk = SCHEDULER_NowMs();
            if (KEYBOARD_Poll() != KEY_INVALID || GPIO_IsPttPressed())
                break;
        }
    }
    CW_RF_LocalEnd(&sess);
    gTrxState.spot_active = false;
    radio_enter_cw_rx();
}

/* ---- Per-contact asymmetric debounced paddle poller inside CW loops ----- */
typedef struct {
    uint8_t   key_cfg;
    bool      jack_armed;
    cwk_deb_t deb;
} deb_input_t;

static void deb_input_init(deb_input_t *d, uint8_t key_cfg, bool jack_armed,
                           uint8_t initial_raw, uint32_t now_us)
{
    d->key_cfg    = key_cfg;
    d->jack_armed = jack_armed;
    CWK_DebInit(&d->deb, initial_raw, now_us);
}

static uint8_t poll_inputs_debounced(deb_input_t *d, uint32_t now_us)
{
    if ((now_us - d->deb.last_us) < 1000u)
        return d->deb.stable;
    const uint8_t raw = CW_RF_ReadInputsRaw(d->key_cfg, true, d->jack_armed);
    return CWK_DebTick(&d->deb, raw, now_us);
}

static bool tx_safety_ok(bool want_rf)
{
    if (SerialConfigInProgress())
        return false;
    if (!want_rf)
        return true;
    if (gBatteryDisplayLevel == 0u || gBatteryDisplayLevel > 6u) {
        gTrxState.vfo_alert = 3u;
        return false;
    }
    if (!CW_RF_IsTxAllowed(gCwCfg.freq_10hz, gCwCfg.tx_unlock != 0u)) {
        gTrxState.vfo_alert = 2u;
        return false;
    }
    gTrxState.vfo_alert = 0u;
    return true;
}

/* ---- Manual On-Air / Practice CW TX Session ----------------------------- */
typedef struct {
    deb_input_t *deb;
    cwk_state_t *keyer;
} tx_ramp_poll_t;

static void tx_ramp_poll_cb(void *arg)
{
    tx_ramp_poll_t *p = (tx_ramp_poll_t *)arg;
    const uint32_t now_us = CW_RF_NowUs();
    const uint8_t in = poll_inputs_debounced(p->deb, now_us);
    const uint8_t cl = CWK_DebConsumeClosed(&p->deb->deb);
    cwk_event_t ev;
    (void)CWK_StepEx(p->keyer, (in & CW_IN_LEFT) != 0u, (in & CW_IN_RIGHT) != 0u,
                     (in & CW_IN_PTT) != 0u, cl, now_us, SCHEDULER_NowMs(), &ev);
}

static void run_cw_tx_session(uint8_t initial_raw)
{
    const uint16_t bkin_ms = CW_GetBreakInMs(gCwCfg.break_in_idx);
    const bool     rf_en   = (bkin_ms > 0u);
    if (!tx_safety_ok(rf_en)) {
        UI_RenderActive();
        return;
    }

    const bool use_jack = (gCwCfg.key_input == CW_KEY_JACK35 || gCwCfg.key_input == CW_KEY_BOTH) &&
                          (initial_raw != CW_IN_PTT);
    const uint32_t hang_ms  = rf_en ? (uint32_t)bkin_ms : 600u;
    const uint32_t tot_ms   = (uint32_t)gCwCfg.tot_s * 1000u;

    cw_rf_sess_t sess;
    cwk_state_t  keyer;
    CWK_Init(&keyer, &gCwCfg.keyer);
    CW_DecTxResetTiming(&gTrxState.dec, gCwCfg.keyer.wpm);

    gCurrentFunction = rf_en ? FUNCTION_TRANSMIT : FUNCTION_FOREGROUND;
    gTrxState.in_tx  = true;
    BACKLIGHT_TurnOn();
    UI_RenderActive();

    CW_RF_TxBegin(&sess, rf_en, gCwCfg.freq_10hz, gCwCfg.power,
                  gCwCfg.pitch_hz, gCwCfg.sidetone_vol, gCwCfg.xtal_cal, use_jack);

    const uint32_t start_ms = SCHEDULER_NowMs();
    uint32_t last_act_ms    = start_ms;
    uint32_t last_chk_ms    = start_ms;
    const uint16_t dit_ms   = CWK_DitMs(gCwCfg.keyer.wpm);

    deb_input_t deb;
    deb_input_init(&deb, gCwCfg.key_input, use_jack, initial_raw, CW_RF_NowUs());
    tx_ramp_poll_t rp = { .deb = &deb, .keyer = &keyer };

    bool aborted = false;
    while (1) {
        const uint32_t now_us = CW_RF_NowUs();
        const uint32_t now_ms = SCHEDULER_NowMs();
        const uint8_t  in     = poll_inputs_debounced(&deb, now_us);
        const uint8_t  cl     = CWK_DebConsumeClosed(&deb.deb);

        CW_RF_TxService(&sess);

        if ((now_ms - last_chk_ms) >= 40u) {
            last_chk_ms = now_ms;
            USB_ProtoService();
            if (SerialConfigInProgress() || gUsbCatReq.ky_abort) {
                aborted = true;
                break;
            }
            if (rf_en && (now_ms - start_ms) >= tot_ms) {
                gTrxState.vfo_alert = 1u;
                aborted = true;
                break;
            }
            const KEY_Code_t k = KEYBOARD_Poll();
            if (k != KEY_INVALID &&
                !((gCwCfg.key_input == CW_KEY_SIDE || gCwCfg.key_input == CW_KEY_BOTH) &&
                  (k == KEY_SIDE1 || k == KEY_SIDE2)))
            {
                aborted = true;
                break;
            }
        }

        cwk_event_t ev;
        const bool kd = CWK_StepEx(&keyer, (in & CW_IN_LEFT) != 0u, (in & CW_IN_RIGHT) != 0u,
                                   (in & CW_IN_PTT) != 0u, cl, now_us, now_ms, &ev);
        CW_RF_TxKeySet(&sess, kd, tx_ramp_poll_cb, &rp);

        if (ev.type == CWK_EV_DIT) {
            CW_DecTxElem(&gTrxState.dec, false, now_ms, dit_ms);
            last_act_ms = now_ms;
        } else if (ev.type == CWK_EV_DAH) {
            CW_DecTxElem(&gTrxState.dec, true, now_ms, dit_ms);
            last_act_ms = now_ms;
        } else if (ev.type == CWK_EV_STRAIGHT_UP) {
            CW_DecTxMark(&gTrxState.dec, ev.mark_ms, now_ms, dit_ms);
            last_act_ms = now_ms;
        }

        if (kd || !CWK_IsIdle(&keyer)) {
            last_act_ms = now_ms;
        } else {
            CW_DecTxTick(&gTrxState.dec, now_ms, false);
            if (gTrxState.dec.tx_dirty) {
                gTrxState.dec.tx_dirty = false;
                UI_TrxBlitTxPartial();
            }
            if ((now_ms - last_act_ms) >= hang_ms)
                break;
        }
    }

    CW_DecTxFlush(&gTrxState.dec);
    CW_RF_TxEnd(&sess);
    gUsbCatReq.ky_abort = false;
    if (aborted)
        CW_RF_ResetJackArm();
    radio_enter_cw_rx();
}

/* ---- Automatic Text TX (CAT KY or CW Memory M1..M8) --------------------- */
static void run_cw_text_tx(const char *text, bool repeat_beacon)
{
    const uint16_t bkin_ms = CW_GetBreakInMs(gCwCfg.break_in_idx);
    const bool     rf_en   = (bkin_ms > 0u);
    if (!tx_safety_ok(rf_en)) {
        UI_RenderActive();
        return;
    }

    uint8_t syms[MPLAY_MAX_SYMS];
    const uint8_t slen = MORSE_ParseText(text, gCwCfg.my_call, syms, sizeof(syms));
    if (slen == 0u) return;

    cw_rf_sess_t sess;
    mplay_t      player;
    MPLAY_Init(&player);
    MPLAY_SetTiming(&player, gCwCfg.keyer.wpm, gCwCfg.keyer.wpm,
                    false, 3u, 7u, 0u, gCwCfg.pitch_hz, 0u);

    gCurrentFunction = rf_en ? FUNCTION_TRANSMIT : FUNCTION_FOREGROUND;
    gTrxState.in_tx  = true;
    gUsbCatReq.ky_abort = false;
    BACKLIGHT_TurnOn();
    UI_RenderActive();

    CW_RF_TxBegin(&sess, rf_en, gCwCfg.freq_10hz, gCwCfg.power,
                  gCwCfg.pitch_hz, gCwCfg.sidetone_vol, gCwCfg.xtal_cal, false);

    const uint32_t tot_ms = (uint32_t)gCwCfg.tot_s * 1000u;
    bool keep_going = true;

    while (keep_going) {
        const uint32_t start_ms = SCHEDULER_NowMs();
        MPLAY_StartSyms(&player, syms, slen, false, start_ms);
        uint32_t last_chk = start_ms;

        while (MPLAY_IsBusy(&player)) {
            const uint32_t now_ms = SCHEDULER_NowMs();
            const uint16_t hz = MPLAY_Step(&player, now_ms);
            CW_RF_TxKeySet(&sess, hz > 0u, NULL, NULL);
            CW_RF_TxService(&sess);

            if (player.sym_just_started && player.sym_idx < slen) {
                CW_DecTxSym(&gTrxState.dec, syms[player.sym_idx]);
                gTrxState.dec.tx_dirty = false;
                UI_TrxBlitTxPartial();
            }

            if ((now_ms - last_chk) >= 20u) {
                last_chk = now_ms;
                USB_ProtoService();
                if (gUsbCatReq.ky_abort || SerialConfigInProgress() ||
                    GPIO_IsPttPressed() || KEYBOARD_Poll() != KEY_INVALID ||
                    (rf_en && (now_ms - start_ms) >= tot_ms))
                {
                    keep_going = false;
                    break;
                }
            }
        }
        CW_RF_TxKeySet(&sess, false, NULL, NULL);

        if (!repeat_beacon || gCwCfg.mem_repeat_s == 0u || !keep_going)
            break;

        /* Wait repeat interval with instant abort */
        const uint32_t wait_end = SCHEDULER_NowMs() + (uint32_t)gCwCfg.mem_repeat_s * 1000u;
        while ((int32_t)(SCHEDULER_NowMs() - wait_end) < 0) {
            CW_RF_TxService(&sess);
            USB_ProtoService();
            if (gUsbCatReq.ky_abort || GPIO_IsPttPressed() || KEYBOARD_Poll() != KEY_INVALID) {
                keep_going = false;
                break;
            }
            SYSTEM_DelayMs(15);
        }
    }

    CW_DecTxFlush(&gTrxState.dec);
    CW_RF_TxEnd(&sess);
    gUsbCatReq.ky_pending = false;
    gUsbCatReq.ky_abort   = false;
    radio_enter_cw_rx();
}

/* ---- Debounced Keypad Event Poller for Interactive Loops ---------------- */
typedef struct {
    KEY_Code_t last;
    KEY_Code_t latched;
    uint32_t   down_ms;
    uint32_t   rep_ms;
    bool       long_sent;
} key_fsm_t;

static bool poll_key_event(key_fsm_t *kf, uint32_t now_ms, bool ignore_side,
                           KEY_Code_t *out_key, bool *out_long)
{
    KEY_Code_t k = KEYBOARD_Poll();
    if (ignore_side && (k == KEY_SIDE1 || k == KEY_SIDE2))
        k = KEY_INVALID;

    if (k == KEY_INVALID) {
        if (kf->latched != KEY_INVALID && !kf->long_sent) {
            *out_key  = kf->latched;
            *out_long = false;
            kf->latched = KEY_INVALID;
            kf->last    = KEY_INVALID;
            return true;
        }
        kf->latched   = KEY_INVALID;
        kf->last      = KEY_INVALID;
        kf->long_sent = false;
        return false;
    }

    if (k != kf->last) {
        kf->last      = k;
        kf->down_ms   = now_ms;
        kf->long_sent = false;
        return false;
    }

    if (kf->latched != k && (now_ms - kf->down_ms) >= 25u) {
        kf->latched = k;
        kf->rep_ms  = now_ms;
    } else if (kf->latched == k && (now_ms - kf->down_ms) >= 450u) {
        if (!kf->long_sent || (now_ms - kf->rep_ms) >= 120u) {
            kf->long_sent = true;
            kf->rep_ms    = now_ms;
            *out_key      = k;
            *out_long     = true;
            return true;
        }
    }
    return false;
}

static void run_qsobot_session(void);

/* ---- Zero-RF Morse Trainer Session Loop --------------------------------- */
static void run_trainer_session(mt_mode_t mode)
{
    const GUI_DisplayType_t return_disp = (gScreenToDisplay == DISPLAY_HUB) ? DISPLAY_HUB : DISPLAY_MENU;
    const bool use_jack = (gCwCfg.key_input == CW_KEY_JACK35 || gCwCfg.key_input == CW_KEY_BOTH);
    cw_rf_sess_t sess;

    memset(&gTrainerUi, 0, sizeof(gTrainerUi));
    MT_Start(&gTrainer, mode, SCHEDULER_NowMs() ^ 0x5A3C19E7u, SCHEDULER_NowMs());
    GUI_SelectNextDisplay(DISPLAY_TRAINER);
    BACKLIGHT_TurnOn();

    /* HARD ZERO RF: PLL/VCO/PA/PA_ENABLE all OFF */
    CW_RF_LocalBegin(&sess, gCwCfg.sidetone_vol, use_jack);

    deb_input_t deb;
    deb_input_init(&deb, gCwCfg.key_input, use_jack, 0u, CW_RF_NowUs());
    key_fsm_t kf = { .last = KEY_INVALID, .latched = KEY_INVALID };
    uint32_t last_ui_ms   = 0u;
    uint32_t last_key_ms  = 0u;
    uint32_t last_diag_ms = 0u;
    uint32_t last_batt_ms = 0u;
    uint16_t last_gen_cnt = 0u;

    UI_RenderActive();

    bool running    = true;
    bool launch_qso = false;
    while (running) {
        const uint32_t now_us = CW_RF_NowUs();
        const uint32_t now_ms = SCHEDULER_NowMs();
        const uint8_t  in     = poll_inputs_debounced(&deb, now_us);
        const uint8_t  cl     = CWK_DebConsumeClosed(&deb.deb);

        const bool left = (in & CW_IN_LEFT)  != 0u;
        const bool right= (in & CW_IN_RIGHT) != 0u;
        const bool ptt  = (in & CW_IN_PTT)   != 0u;

        const bool dit  = gCwCfg.keyer.swap ? right : left;
        const bool dah  = gCwCfg.keyer.swap ? left  : right;

        if (dit != gTrainerUi.live_dit || dah != gTrainerUi.live_dah || ptt != gTrainerUi.live_ptt) {
            gTrainerUi.live_dit = dit;
            gTrainerUi.live_dah = dah;
            gTrainerUi.live_ptt = ptt;
            gTrainer.dirty      = true;
            if (left || right || ptt)
                BACKLIGHT_TurnOn();
            /* Touching any paddle dismisses Action Panel immediately (Alt2 UX) */
            if (gTrainerUi.panel_open && (left || right || ptt)) {
                gTrainerUi.panel_open = false;
                MT_ActionSetUiHold(&gTrainer, false, now_ms);
            }
        }

        if ((gTrainer.mode == MT_MODE_PADDLE || (gTrainer.guided && gTrainer.g_step == 0u)) &&
            (now_ms - last_diag_ms) >= 120u)
        {
            last_diag_ms = now_ms;
            CW_RF_ReadDiag(true, &gTrainerUi.hw_diag);
            gTrainer.dirty = true;
        }

        /* Save previous word for Generator history */
        if (gTrainer.gen_words_sent != last_gen_cnt && gTrainer.prompt_len > 0u) {
            last_gen_cnt = gTrainer.gen_words_sent;
            uint8_t o = 0u;
            for (uint8_t i = 0u; i < gTrainer.prompt_len && o + 1u < sizeof(gTrainerUi.prev_word); i++)
                gTrainerUi.prev_word[o++] = MORSE_ShortChar(gTrainer.prompt[i]);
            gTrainerUi.prev_word[o] = '\0';
        }

        const uint16_t hz = MT_StepEx(&gTrainer, left, right, ptt, cl, now_us, now_ms);
        CW_RF_LocalToneSet(&sess, hz);
        CW_RF_LocalService(&sess);

        if ((now_ms - last_key_ms) >= 20u) {
            last_key_ms = now_ms;
            USB_ProtoService();
            BACKLIGHT_Update();

            KEY_Code_t key;
            bool is_long;
            const bool ig_side = (gCwCfg.key_input == CW_KEY_SIDE || gCwCfg.key_input == CW_KEY_BOTH);
            if (poll_key_event(&kf, now_ms, ig_side, &key, &is_long)) {
                BACKLIGHT_TurnOn();
                if (gTrainerUi.panel_open) {
                    if (key == KEY_EXIT) {
                        gTrainerUi.panel_open = false;
                        MT_ActionSetUiHold(&gTrainer, false, now_ms);
                    } else if (key == KEY_UP) {
                        gTrainerUi.panel_cursor = (uint8_t)((gTrainerUi.panel_cursor + gTrainerUi.panel_count - 1u) % gTrainerUi.panel_count);
                    } else if (key == KEY_DOWN) {
                        gTrainerUi.panel_cursor = (uint8_t)((gTrainerUi.panel_cursor + 1u) % gTrainerUi.panel_count);
                    } else if (key == KEY_MENU) {
                        const uint8_t act = gTrainerUi.panel_items[gTrainerUi.panel_cursor];
                        gTrainerUi.panel_open = false;
                        MT_ActionSetUiHold(&gTrainer, false, now_ms);
                        switch (act) {
                            case TACT_REPEAT:      MT_ActionRepeat(&gTrainer, now_ms); break;
                            case TACT_SKIP:        MT_ActionSkip(&gTrainer, now_ms); break;
                            case TACT_SUBMIT:      MT_ActionSubmit(&gTrainer, now_ms); break;
                            case TACT_PROMPT_MODE: MT_ActionCyclePromptMode(&gTrainer); break;
                            case TACT_ADD_CHAR:    (void)MT_ActionAddNextChar(&gTrainer, now_ms); break;
                            case TACT_SWAP_PADDLE: MT_ActionSwapPaddles(&gTrainer); break;
                            case TACT_SUMMARY:     MT_ActionFinishSummary(&gTrainer, now_ms); break;
                            case TACT_END_SESSION: running = false; break;
                            default: break;
                        }
                    }
                    gTrainer.dirty = true;
                } else {
                    const mt_mode_t cur_m = gTrainer.mode;
                    if (key == KEY_EXIT) {
                        running = false;
                    } else if (key == KEY_MENU) {
                        if (cur_m == MT_MODE_PADDLE ||
                            (gTrainer.guided && gTrainer.g_step == 0u && gTrainer.state != MT_ST_STEP_DONE))
                        {
                            MT_ActionSwapPaddles(&gTrainer);
                        } else if (gTrainer.state == MT_ST_SUMMARY) {
                            if (MT_ActionApplyRec(&gTrainer, now_ms)) {
                                launch_qso = true;
                                running    = false;
                            }
                        } else if (gTrainer.state == MT_ST_ARMED) {
                            MT_ActionStartOrPause(&gTrainer, now_ms);
                        } else {
                            MT_ActionSetUiHold(&gTrainer, true, now_ms);
                            UI_TrainerBuildPanel();
                            gTrainerUi.panel_open = true;
                        }
                    } else if (key == KEY_UP) {
                        if (cur_m == MT_MODE_KOCH_PREVIEW) MT_ActionPreviewStep(&gTrainer, 1, now_ms);
                        else                               MT_ActionAdjustWpm(&gTrainer, 1);
                    } else if (key == KEY_DOWN) {
                        if (cur_m == MT_MODE_KOCH_PREVIEW) MT_ActionPreviewStep(&gTrainer, -1, now_ms);
                        else                               MT_ActionAdjustWpm(&gTrainer, -1);
                    } else if (key == KEY_STAR) {
                        if (gTrainer.state == MT_ST_SUMMARY)
                            MT_ActionStartOrPause(&gTrainer, now_ms);
                        else if (cur_m == MT_MODE_FREE)
                            MT_ActionFreeClear(&gTrainer);
                        else if (cur_m == MT_MODE_PADDLE)
                            running = false;
                        else if (gTrainer.guided && (gTrainer.g_step == 0u || gTrainer.g_step == 1u))
                            MT_ActionSkip(&gTrainer, now_ms);
                        else if (cur_m == MT_MODE_GEN || cur_m == MT_MODE_KOCH_GEN)
                            MT_ActionStartOrPause(&gTrainer, now_ms);
                        else
                            MT_ActionRepeat(&gTrainer, now_ms);
                    } else if (key == KEY_0) {
                        MT_ActionCyclePromptMode(&gTrainer);
                    } else if (cur_m == MT_MODE_FREE && key >= KEY_1 && key <= KEY_8) {
                        MT_ActionFreePlayMem(&gTrainer, (uint8_t)(key - KEY_1), now_ms);
                    }
                    gTrainer.dirty = true;
                }
            }
        }

        if (gNextTimeslice_500ms) {
            gNextTimeslice_500ms = false;
            if (gBacklightCountdown_500ms > 0u && --gBacklightCountdown_500ms == 0u)
                BACKLIGHT_TurnOff();
            if ((now_ms - last_batt_ms) >= 2000u) {
                last_batt_ms = now_ms;
                BATTERY_Sample();
                gTrainer.dirty = true;
            }
            if (gLowBattery) {
                gLowBatteryBlink = !gLowBatteryBlink;
                gTrainer.dirty = true;
            }
        }

        if (gTrainer.dirty && (now_ms - last_ui_ms) >= 45u) {
            gTrainer.dirty = false;
            last_ui_ms     = now_ms;
            UI_RenderActive();
        }
    }

    MT_Stop(&gTrainer, SCHEDULER_NowMs());
    CW_RF_LocalEnd(&sess);
    CW_RF_ResetJackArm();
    GUI_SelectNextDisplay(return_disp);
    if (launch_qso) {
        run_qsobot_session();
        return;
    }
    radio_enter_cw_rx();
}

/* ---- Zero-RF QSO Bot Session Loop --------------------------------------- */
static void run_qsobot_session(void)
{
    const GUI_DisplayType_t return_disp = (gScreenToDisplay == DISPLAY_HUB) ? DISPLAY_HUB : DISPLAY_MENU;
    const bool use_jack = (gCwCfg.key_input == CW_KEY_JACK35 || gCwCfg.key_input == CW_KEY_BOTH);
    cw_rf_sess_t sess;
    cwk_state_t  keyer;
    CWK_Init(&keyer, &gCwCfg.keyer);

    QSO_Start(&gTrainerUi.qso, gCwCfg.train.qso_style, gCwCfg.train.qso_diff,
              SCHEDULER_NowMs() ^ 0x91827364u, SCHEDULER_NowMs());
    gTrainerUi.qso_pat[0] = '\0';
    GUI_SelectNextDisplay(DISPLAY_QSOBOT);
    BACKLIGHT_TurnOn();

    CW_RF_LocalBegin(&sess, gCwCfg.sidetone_vol, use_jack);

    deb_input_t deb;
    deb_input_init(&deb, gCwCfg.key_input, use_jack, 0u, CW_RF_NowUs());
    key_fsm_t kf = { .last = KEY_INVALID, .latched = KEY_INVALID };
    uint8_t  cur_code = 1u, cur_depth = 0u, cur_dahs = 0u;
    uint32_t last_up_ms = 0u, last_ui_ms = 0u, last_key_ms = 0u, last_batt_ms = 0u;
    uint16_t sk_dit = CWK_DitMs(gCwCfg.keyer.wpm);
    bool     word_gap_sent = true;
    uint8_t  prev_in = 0u;

    UI_RenderActive();

    bool running = true;
    while (running) {
        const uint32_t now_us = CW_RF_NowUs();
        const uint32_t now_ms = SCHEDULER_NowMs();
        const uint8_t  in     = poll_inputs_debounced(&deb, now_us);
        const uint8_t  cl     = CWK_DebConsumeClosed(&deb.deb);
        if (in && !prev_in)
            BACKLIGHT_TurnOn();
        prev_in = in;

        cwk_event_t ev;
        const bool kd = CWK_StepEx(&keyer, (in & CW_IN_LEFT) != 0u, (in & CW_IN_RIGHT) != 0u,
                                   (in & CW_IN_PTT) != 0u, cl, now_us, now_ms, &ev);

        if (ev.type == CWK_EV_DIT || ev.type == CWK_EV_DAH ||
            (ev.type == CWK_EV_STRAIGHT_UP && ev.mark_ms >= 15u))
        {
            const bool is_dah = (ev.type == CWK_EV_DAH) ||
                                (ev.type == CWK_EV_STRAIGHT_UP && ev.mark_ms >= (uint32_t)sk_dit * 2u);
            last_up_ms    = now_ms;
            word_gap_sent = false;
            if (is_dah && cur_dahs < 255u) cur_dahs++;
            if (cur_depth < MORSE_ELEMENTS_MAX) {
                gTrainerUi.qso_pat[cur_depth]      = is_dah ? '-' : '.';
                gTrainerUi.qso_pat[cur_depth + 1u] = '\0';
                cur_code = (uint8_t)((cur_code << 1) | (is_dah ? 1u : 0u));
            }
            if (cur_depth < 255u) cur_depth++;
            if (cur_dahs == 0u) {
                if (cur_depth >= 10u)     strcpy(gTrainerUi.qso_pat, "<CLR>");
                else if (cur_depth >= 7u) strcpy(gTrainerUi.qso_pat, "<ERR>");
            }
            gTrainerUi.qso.dirty = true;
        }

        if (!kd && CWK_IsIdle(&keyer)) {
            const uint32_t dit = CWK_DitMs(gCwCfg.keyer.wpm);
            const uint32_t gap = now_ms - last_up_ms;
            if (cur_depth > 0u && gap >= (dit * 24u) / 10u) {
                if (cur_depth >= 10u && cur_dahs == 0u) {
                    gTrainerUi.qso.user_len    = 0u;
                    gTrainerUi.qso.user_buf[0] = '\0';
                    gTrainerUi.qso.user_keying = false;
                    gTrainerUi.qso.dirty       = true;
                } else {
                    const uint8_t sym = (cur_depth >= 7u && cur_dahs == 0u)
                                      ? MORSE_ERASE
                                      : ((cur_depth <= MORSE_ELEMENTS_MAX) ? MORSE_Decode(cur_code) : 0u);
                    if (sym) QSO_OnUserSym(&gTrainerUi.qso, sym, now_ms);
                }
                cur_code  = 1u;
                cur_depth = 0u;
                cur_dahs  = 0u;
                gTrainerUi.qso_pat[0] = '\0';
            } else if (!word_gap_sent && gap >= dit * 6u) {
                word_gap_sent = true;
                QSO_OnUserWordGap(&gTrainerUi.qso, now_ms);
            }
        }

        const uint16_t bot_hz = QSO_Step(&gTrainerUi.qso, now_ms, kd);
        const uint16_t out_hz = kd ? MPLAY_ApplyToneShift(gCwCfg.pitch_hz, gCwCfg.tone_shift) : bot_hz;
        CW_RF_LocalToneSet(&sess, out_hz);
        CW_RF_LocalService(&sess);

        if ((now_ms - last_key_ms) >= 20u) {
            last_key_ms = now_ms;
            USB_ProtoService();
            BACKLIGHT_Update();
            KEY_Code_t key;
            bool is_long;
            const bool ig_side = (gCwCfg.key_input == CW_KEY_SIDE || gCwCfg.key_input == CW_KEY_BOTH);
            if (poll_key_event(&kf, now_ms, ig_side, &key, &is_long)) {
                BACKLIGHT_TurnOn();
                if (key == KEY_EXIT)       running = false;
                else if (key == KEY_STAR)  QSO_RepeatLast(&gTrainerUi.qso, now_ms);
                else if (key == KEY_F || key == KEY_MENU) QSO_NextStation(&gTrainerUi.qso, now_ms);
                else if (key == KEY_UP && gTrainerUi.qso.bot_wpm < 40u) {
                    gTrainerUi.qso.bot_wpm++;
                    gTrainerUi.qso.dirty = true;
                } else if (key == KEY_DOWN && gTrainerUi.qso.bot_wpm > 8u) {
                    gTrainerUi.qso.bot_wpm--;
                    if (gTrainerUi.qso.bot_pace > gTrainerUi.qso.bot_wpm)
                        gTrainerUi.qso.bot_pace = gTrainerUi.qso.bot_wpm;
                    gTrainerUi.qso.dirty = true;
                }
            }
        }

        if (gNextTimeslice_500ms) {
            gNextTimeslice_500ms = false;
            if (gBacklightCountdown_500ms > 0u && --gBacklightCountdown_500ms == 0u)
                BACKLIGHT_TurnOff();
            if ((now_ms - last_batt_ms) >= 2000u) {
                last_batt_ms = now_ms;
                BATTERY_Sample();
                gTrainerUi.qso.dirty = true;
            }
            if (gLowBattery) {
                gLowBatteryBlink = !gLowBatteryBlink;
                gTrainerUi.qso.dirty = true;
            }
        }

        if (gTrainerUi.qso.dirty && (now_ms - last_ui_ms) >= 50u) {
            gTrainerUi.qso.dirty = false;
            last_ui_ms           = now_ms;
            UI_RenderActive();
        }
    }

    QSO_Stop(&gTrainerUi.qso);
    CW_RF_LocalEnd(&sess);
    CW_RF_ResetJackArm();
    GUI_SelectNextDisplay(return_disp);
    radio_enter_cw_rx();
}

/* ---- Handle Keypad Events in Non-Training Screens ----------------------- */
static void handle_trx_key(KEY_Code_t key, bool is_long)
{
    if (key == KEY_F) {
        gWasFKeyPressed = !gWasFKeyPressed;
        gUpdateDisplay  = true;
        return;
    }

    /* Direct frequency entry digits (when F not pressed) */
    if (!gWasFKeyPressed && key >= KEY_0 && key <= KEY_9) {
        if (gTrxState.input_len < 8u) {
            gTrxState.input_digits[gTrxState.input_len++] = (char)('0' + (key - KEY_0));
            gTrxState.input_digits[gTrxState.input_len]   = '\0';
        }
        if (gTrxState.input_len >= 6u && (gTrxState.input_len == 8u)) {
            uint32_t f = 0u;
            for (uint8_t i = 0u; i < 8u; i++)
                f = f * 10u + (uint32_t)(gTrxState.input_digits[i] - '0');
            gTrxState.input_len = 0u;
            if (CW_RF_IsRxValid(f)) {
                gCwCfg.freq_10hz   = f;
                gCwCfg.active_chan = 0xFFu;
                (void)CW_StoreSaveSettings();
                radio_enter_cw_rx();
            }
        }
        gUpdateDisplay = true;
        return;
    }

    if (gTrxState.input_len > 0u) {
        if (key == KEY_MENU) {
            /* Pad remaining digits with 0s and tune */
            while (gTrxState.input_len < 8u)
                gTrxState.input_digits[gTrxState.input_len++] = '0';
            uint32_t f = 0u;
            for (uint8_t i = 0u; i < 8u; i++)
                f = f * 10u + (uint32_t)(gTrxState.input_digits[i] - '0');
            gTrxState.input_len = 0u;
            if (CW_RF_IsRxValid(f)) {
                gCwCfg.freq_10hz   = f;
                gCwCfg.active_chan = 0xFFu;
                (void)CW_StoreSaveSettings();
                radio_enter_cw_rx();
            }
            gUpdateDisplay = true;
            return;
        }
        if (key == KEY_EXIT) {
            gTrxState.input_len = 0u;
            gUpdateDisplay = true;
            return;
        }
    }

    /* F-key Quick Shortcuts */
    if (gWasFKeyPressed) {
        gWasFKeyPressed = false;
        switch (key) {
            case KEY_1: GUI_SelectNextDisplay(DISPLAY_HUB);      return;
            case KEY_2: GUI_SelectNextDisplay(DISPLAY_MEMORIES); return;
            case KEY_3: GUI_SelectNextDisplay(DISPLAY_CHANNELS); return;
            case KEY_4:
                gCwCfg.break_in_idx = (gCwCfg.break_in_idx == 0u) ? 3u : 0u;
                (void)CW_StoreSaveSettings();
                gUpdateDisplay = true;
                return;
            case KEY_5:
                gCwCfg.power = (uint8_t)((gCwCfg.power + 1u) % CW_PWR_COUNT);
                (void)CW_StoreSaveSettings();
                gUpdateDisplay = true;
                return;
            case KEY_6:
                gCwCfg.rit_en = gCwCfg.rit_en ? 0u : 1u;
                if (!gCwCfg.rit_en) gCwCfg.rit_10hz = 0;
                radio_enter_cw_rx();
                return;
            case KEY_7:
                gCwCfg.step_idx = (uint8_t)((gCwCfg.step_idx + 1u) % 8u);
                (void)CW_StoreSaveSettings();
                gUpdateDisplay = true;
                return;
            case KEY_8:
                gCwCfg.keyer.mode = (uint8_t)((gCwCfg.keyer.mode + 1u) % CWK_MODE_COUNT);
                (void)CW_StoreSaveSettings();
                gUpdateDisplay = true;
                return;
            case KEY_9:
                gCwCfg.squelch = (uint8_t)((gCwCfg.squelch + 1u) % 10u);
                radio_enter_cw_rx();
                return;
            case KEY_0:
                run_spot_tone();
                return;
            case KEY_UP:
                if (gCwCfg.keyer.wpm < 60u) { gCwCfg.keyer.wpm++; gUpdateDisplay = true; }
                return;
            case KEY_DOWN:
                if (gCwCfg.keyer.wpm > 5u) { gCwCfg.keyer.wpm--; gUpdateDisplay = true; }
                return;
            default:
                gUpdateDisplay = true;
                return;
        }
    }

    /* Normal TRX keys */
    if (key == KEY_UP || key == KEY_DOWN) {
        const int32_t dir = (key == KEY_UP) ? 1 : -1;
        if (gCwCfg.rit_en) {
            int32_t r = (int32_t)gCwCfg.rit_10hz + dir * (is_long ? 10 : 5);
            if (r < -200) r = -200;
            if (r >  200) r =  200;
            gCwCfg.rit_10hz = (int16_t)r;
            radio_enter_cw_rx();
        } else {
            const uint32_t step = CW_GetStep10Hz(gCwCfg.step_idx) * (is_long ? 10u : 1u);
            const uint32_t nf   = (dir > 0) ? (gCwCfg.freq_10hz + step)
                                            : ((gCwCfg.freq_10hz > step) ? (gCwCfg.freq_10hz - step) : gCwCfg.freq_10hz);
            if (CW_RF_IsRxValid(nf)) {
                gCwCfg.freq_10hz   = nf;
                gCwCfg.active_chan = 0xFFu;
                radio_enter_cw_rx();
            }
        }
    } else if (key == KEY_STAR) {
        (void)CW_DecCycleMargin(&gTrxState.dec);
        gUpdateDisplay = true;
    } else if (key == KEY_EXIT) {
        CW_DecClear(&gTrxState.dec);
        gTrxState.vfo_alert = 0u;
        gUpdateDisplay = true;
    } else if (key == KEY_MENU) {
        UI_MenuOpen();
        GUI_SelectNextDisplay(DISPLAY_MENU);
    }
}

static void handle_screen_key(KEY_Code_t key, bool is_long)
{
    BACKLIGHT_TurnOn();

    if (gScreenToDisplay == DISPLAY_MAIN) {
        handle_trx_key(key, is_long);
        return;
    }

    if (gScreenToDisplay == DISPLAY_HUB) {
        if (key == KEY_EXIT) {
            GUI_SelectNextDisplay(DISPLAY_MAIN);
            return;
        }
        if (key == KEY_UP) {
            gTrxState.hub_cursor = (uint8_t)((gTrxState.hub_cursor + 7u) % 8u);
            gUpdateDisplay = true;
            return;
        }
        if (key == KEY_DOWN) {
            gTrxState.hub_cursor = (uint8_t)((gTrxState.hub_cursor + 1u) % 8u);
            gUpdateDisplay = true;
            return;
        }
        if (key >= KEY_1 && key <= KEY_8) {
            gTrxState.hub_cursor = (uint8_t)(key - KEY_1);
            key = KEY_MENU;
        }
        if (key == KEY_MENU) {
            switch (gTrxState.hub_cursor) {
                case 0: run_trainer_session(MT_MODE_GUIDED); break;
                case 1: UI_MenuOpenView(MVIEW_TRAINER_HUB); GUI_SelectNextDisplay(DISPLAY_MENU); break;
                case 2: run_trainer_session(MT_MODE_ECHO); break;
                case 3: run_trainer_session(MT_MODE_GEN); break;
                case 4: run_qsobot_session(); break;
                case 5: run_trainer_session(MT_MODE_FREE); break;
                case 6: gTrainerUi.stats_page = 0u; GUI_SelectNextDisplay(DISPLAY_STATS); break;
                case 7: run_trainer_session(MT_MODE_PADDLE); break;
            }
        }
        return;
    }

    if (gScreenToDisplay == DISPLAY_MEMORIES) {
        if (key == KEY_EXIT) { GUI_SelectNextDisplay(DISPLAY_MAIN); return; }
        if (key == KEY_UP)   { gTrxState.mem_cursor = (uint8_t)((gTrxState.mem_cursor + CW_MEM_COUNT - 1u) % CW_MEM_COUNT); gUpdateDisplay = true; return; }
        if (key == KEY_DOWN) { gTrxState.mem_cursor = (uint8_t)((gTrxState.mem_cursor + 1u) % CW_MEM_COUNT); gUpdateDisplay = true; return; }
        if (key == KEY_STAR) {
            UI_MenuStartTextEdit(gTrxState.mem_cursor, MVIEW_CATS);
            GUI_SelectNextDisplay(DISPLAY_MENU);
            return;
        }
        if (key >= KEY_1 && key <= KEY_8) {
            gTrxState.mem_cursor = (uint8_t)(key - KEY_1);
            key = KEY_MENU;
        }
        if (key == KEY_MENU) {
            const uint8_t m = gTrxState.mem_cursor;
            GUI_SelectNextDisplay(DISPLAY_MAIN);
            run_cw_text_tx(gCwCfg.memories[m], (m < 2u && gCwCfg.mem_repeat_s > 0u));
        }
        return;
    }

    if (gScreenToDisplay == DISPLAY_CHANNELS) {
        if (key == KEY_EXIT) { GUI_SelectNextDisplay(DISPLAY_MAIN); return; }
        if (key == KEY_UP)   { gTrxState.chan_cursor = (uint8_t)((gTrxState.chan_cursor + CW_CHAN_COUNT - 1u) % CW_CHAN_COUNT); gUpdateDisplay = true; return; }
        if (key == KEY_DOWN) { gTrxState.chan_cursor = (uint8_t)((gTrxState.chan_cursor + 1u) % CW_CHAN_COUNT); gUpdateDisplay = true; return; }
        if (key == KEY_STAR) {
            /* Save current VFO into highlighted channel */
            cw_channel_t *ch = &gCwCfg.channels[gTrxState.chan_cursor];
            ch->freq_10hz = gCwCfg.freq_10hz;
            ch->power     = gCwCfg.power;
            ch->squelch   = gCwCfg.squelch;
            if (!ch->name[0])
                sprintf(ch->name, "CW CH %02u", (unsigned)(gTrxState.chan_cursor + 1u));
            (void)CW_StoreSaveSettings();
            gUpdateDisplay = true;
            return;
        }
        if (key == KEY_MENU) {
            const cw_channel_t *ch = &gCwCfg.channels[gTrxState.chan_cursor];
            if (CW_RF_IsRxValid(ch->freq_10hz)) {
                gCwCfg.freq_10hz   = ch->freq_10hz;
                gCwCfg.power       = ch->power;
                gCwCfg.squelch     = ch->squelch;
                gCwCfg.active_chan = gTrxState.chan_cursor;
                (void)CW_StoreSaveSettings();
                GUI_SelectNextDisplay(DISPLAY_MAIN);
                radio_enter_cw_rx();
            }
        }
        return;
    }

    if (gScreenToDisplay == DISPLAY_STATS) {
        if (key == KEY_EXIT) {
            GUI_SelectNextDisplay(DISPLAY_MENU);
            return;
        }
        if (key == KEY_STAR || key == KEY_F) {
            gTrainerUi.stats_page = gTrainerUi.stats_page ? 0u : 1u;
            gUpdateDisplay = true;
            return;
        }
        if (gTrainerUi.stats_page == 0u) {
            if (key == KEY_MENU) {
                (void)MT_UnlockNextLesson();
                gUpdateDisplay = true;
            }
        } else {
            uint8_t syms[MORSE_SYMBOLS], lmin, lmax;
            uint64_t smask;
            const uint8_t clen = CW_CorporaLoadCourse(gCwCfg.train.course, gCwCfg.train.licw_carousel,
                                                      gCwProg.custom_course, gCwProg.custom_len,
                                                      syms, &lmin, &lmax, &smask);
            if (key == KEY_UP && clen > 0u) {
                gTrainerUi.stats_cursor = (uint8_t)((gTrainerUi.stats_cursor + clen - 1u) % clen);
                gUpdateDisplay = true;
            } else if (key == KEY_DOWN && clen > 0u) {
                gTrainerUi.stats_cursor = (uint8_t)((gTrainerUi.stats_cursor + 1u) % clen);
                gUpdateDisplay = true;
            } else if (key == KEY_MENU && gTrainerUi.stats_cursor < clen) {
                MT_TogglePracticeSym(syms[gTrainerUi.stats_cursor]);
                gUpdateDisplay = true;
            }
        }
        return;
    }

    if (gScreenToDisplay == DISPLAY_MENU) {
        uint8_t arg = 0u;
        const menu_action_t act = UI_MenuHandleKey(key, is_long, &arg);
        gUpdateDisplay = true;
        switch (act) {
            case MACT_RETURN_TRX:     GUI_SelectNextDisplay(DISPLAY_MAIN); break;
            case MACT_OPEN_STATS:     gTrainerUi.stats_page = 0u; GUI_SelectNextDisplay(DISPLAY_STATS); break;
            case MACT_LAUNCH_TRAINER: run_trainer_session((mt_mode_t)arg); break;
            case MACT_LAUNCH_QSOBOT:  run_qsobot_session(); break;
            case MACT_OPEN_CHANNELS:   GUI_SelectNextDisplay(DISPLAY_CHANNELS); break;
            case MACT_OPEN_MEMORIES:   GUI_SelectNextDisplay(DISPLAY_MEMORIES); break;
            case MACT_RETURN_MEMORIES: GUI_SelectNextDisplay(DISPLAY_MEMORIES); break;
            case MACT_RF_RECONFIG:     radio_enter_cw_rx(); break;
            case MACT_LCD_RECONFIG:
                CW_StoreSyncDriverShim();
                ST7565_ContrastAndInv();
                BACKLIGHT_TurnOn();
                break;
            case MACT_SPOT_TONE:      run_spot_tone(); break;
            default: break;
        }
    }
}

/* ---- Firmware Entry Point ----------------------------------------------- */
void Main(void)
{
    SYSTICK_Init();
    BOARD_Init();

#ifdef ENABLE_FEAT_F4HWN_MULTIBOOT
    /* Resolve active config bank BEFORE any flash reads/writes. */
    PY25Q16_SetBankBase(MB_BankBase(MB_BootResolveState()));
#endif
#ifdef ENABLE_FEAT_F4HWN_FW_ASSETS
    FW_ASSETS_Init(MB_GetRunningSlot());
#endif

    BK4819_Init();
    CW_RF_LoadCalibration();
    CW_StoreInit();
    ST7565_ContrastAndInv();

    for (uint8_t i = 0u; i < 4u; i++)
        BATTERY_Sample();

    /* Enable tickless backlight bring-up BEFORE multiboot selector & boot UIs */
    gK5startup = true;

    BOOT_Mode_t BootMode = BOOT_GetMode();
#ifdef ENABLE_FEAT_F4HWN_MULTIBOOT
    /* Holding MENU at power-on ALWAYS enters the protected multiboot selector
     * BEFORE USB enumeration so rollback to Main (slot 0) is always reachable. */
    if (BootMode == BOOT_MODE_MULTIBOOT) {
        BOOT_ProcessMode(BootMode);
        BootMode = BOOT_MODE_NORMAL;
    }
#endif

#ifdef ENABLE_USB
    VCP_Init();
    USB_ProtoInit();
#endif

    /* Wait for boot keys to be released */
    if (GPIO_IsPttPressed() || KEYBOARD_Poll() != KEY_INVALID) {
        UI_DisplayReleaseKeys();
        BACKLIGHT_TurnOn();
        for (uint8_t stable = 0u; stable < 30u; ) {
            stable = (!GPIO_IsPttPressed() && KEYBOARD_Poll() == KEY_INVALID) ? (uint8_t)(stable + 1u) : 0u;
            SYSTEM_DelayMs(10);
        }
        gKeyReading0     = KEY_INVALID;
        gKeyReading1     = KEY_INVALID;
        gDebounceCounter = 0u;
    }

    UI_DisplayWelcome();
    BACKLIGHT_TurnOn();

    const uint32_t splash_end = SCHEDULER_NowMs() + 700u;
    while ((int32_t)(SCHEDULER_NowMs() - splash_end) < 0) {
        USB_ProtoService();
        if (KEYBOARD_Poll() != KEY_INVALID || GPIO_IsPttPressed())
            break;
        SYSTEM_DelayMs(10);
    }

    memset(&gTrxState, 0, sizeof(gTrxState));
    gTrxState.active_mem_idx = 0xFFu;
    CW_DecInit(&gTrxState.dec, gCwCfg.keyer.wpm);
    CW_DecSetSerialCb(&gTrxState.dec, USB_ProtoSendCwChar);

    GUI_SelectNextDisplay(DISPLAY_MAIN);
    radio_enter_cw_rx();
    UI_RenderActive();

    key_fsm_t kf = { .last = KEY_INVALID, .latched = KEY_INVALID };
    uint32_t last_jack_ms = 0u;
    uint32_t last_batt_ms = 0u;

    /* ---- Main Firmware Event Loop ---- */
    for (;;) {
        const uint32_t now_ms = SCHEDULER_NowMs();

        USB_ProtoService();

        if (gUsbCatReq.freq_changed) {
            gUsbCatReq.freq_changed = false;
            radio_enter_cw_rx();
        }
        if (gUsbCatReq.ky_pending && gScreenToDisplay == DISPLAY_MAIN) {
            gUsbCatReq.ky_pending = false;
            run_cw_text_tx(gUsbCatReq.ky_text, false);
            continue;
        }

        if (gNextTimeslice) {
            gNextTimeslice = false;
            BACKLIGHT_Update();

            /* Side keys trigger CW TX directly on TRX Home when configured */
            const bool side_is_paddle = (gScreenToDisplay == DISPLAY_MAIN && !gWasFKeyPressed &&
                                         (gCwCfg.key_input == CW_KEY_SIDE || gCwCfg.key_input == CW_KEY_BOTH));
            if (side_is_paddle) {
                const uint8_t side = CW_RF_ReadInputsRaw(CW_KEY_SIDE, false, false) & (CW_IN_LEFT | CW_IN_RIGHT);
                if (side != 0u) {
                    run_cw_tx_session(side);
                    continue;
                }
            }

            /* Physical PTT triggers CW TX directly on TRX Home */
            if (gScreenToDisplay == DISPLAY_MAIN && GPIO_IsPttPressed()) {
                run_cw_tx_session(CW_IN_PTT);
                continue;
            }

            KEY_Code_t key;
            bool is_long;
            if (poll_key_event(&kf, now_ms, side_is_paddle, &key, &is_long)) {
                handle_screen_key(key, is_long);
            }
        }

        /* 3.5 mm TRS paddle polling (~3 ms) on TRX Home */
        if (gScreenToDisplay == DISPLAY_MAIN && !SerialConfigInProgress() &&
            (now_ms - last_jack_ms) >= 3u)
        {
            last_jack_ms = now_ms;
            uint8_t trig = 0u;
            if (CW_RF_ServiceJackArm(gCwCfg.key_input, SCHEDULER_GetTick10ms(), &trig)) {
                run_cw_tx_session(trig);
                continue;
            }
        }

        /* Live 5 ms RX RSSI envelope Morse decoder & squelch on TRX Home */
        if (gScreenToDisplay == DISPLAY_MAIN && !SerialConfigInProgress()) {
            if (!s_rx_armed) {
                s_rx_armed    = true;
                s_rx_poll_ms  = now_ms + 145u; /* 150 ms AGC settle holdoff */
                s_rx_ui_ms    = now_ms;
                s_rx_last_len = gTrxState.dec.rx_len;
            } else if ((int32_t)(now_ms - s_rx_poll_ms) >= 5) {
                s_rx_poll_ms = now_ms;
                const uint16_t rssi = CW_RF_ReadRssi();
                CW_DecFeedRxRssi(&gTrxState.dec, rssi, now_ms);

                const bool sq_open = CW_RF_PollSquelch(gCwCfg.squelch, gCwCfg.freq_10hz);
                if (sq_open != gTrxState.rx_open) {
                    gTrxState.rx_open = sq_open;
                    CW_RF_SetRxSpeaker(sq_open);
                    CW_RF_SetGreenLed(sq_open);
                }

                const bool new_char  = (gTrxState.dec.rx_len != s_rx_last_len);
                const bool meter_due = (now_ms - s_rx_ui_ms) >= 80u;
                if ((new_char || (gTrxState.dec.rx_dirty && (now_ms - s_rx_ui_ms) >= 40u) || meter_due) &&
                    !gUpdateDisplay)
                {
                    s_rx_last_len          = gTrxState.dec.rx_len;
                    gTrxState.dec.rx_dirty = false;
                    s_rx_ui_ms             = now_ms;
                    UI_TrxBlitRxPartial();
                }
            }
        } else {
            s_rx_armed = false;
        }

        if (gNextTimeslice_500ms) {
            gNextTimeslice_500ms = false;
            if (gBacklightCountdown_500ms > 0u) {
                if (--gBacklightCountdown_500ms == 0u)
                    BACKLIGHT_TurnOff();
            }
            if ((now_ms - last_batt_ms) >= 2000u) {
                last_batt_ms = now_ms;
                BATTERY_Sample();
                gUpdateStatus = true;
            }
            if (gLowBattery) {
                gLowBatteryBlink = !gLowBatteryBlink;
                gUpdateStatus = true;
            }
        }

        if (gUpdateDisplay || gUpdateStatus)
            UI_RenderActive();
    }
}
