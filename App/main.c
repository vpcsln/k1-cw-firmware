#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "py32f0xx.h"

#include "audio.h"
#include "board.h"
#include "cw/cw_decoder.h"
#include "cw/cw_keyer.h"
#include "cw/cw_rf.h"
#include "cw/cw_rx_dsp.h"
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

static uint32_t s_rx_poll_ms      = 0u;
static uint32_t s_rx_sq_ms        = 0u;
static uint32_t s_rx_ui_ms        = 0u;
static bool     s_rx_armed        = false;
static uint8_t  s_rx_last_len     = 0u;
static uint32_t s_tuner_orig_freq = 0u;
static int16_t  s_tuner_orig_rit  = 0;

static void toggle_flashlight(void)
{
    GPIO_TogglePin(GPIO_PIN_FLASHLIGHT);
    gTrxState.flashlight_on = GPIO_IsOutputPinSet(GPIO_PIN_FLASHLIGHT);
    gUpdateDisplay = true;
}

static void open_cw_tuner(void)
{
    s_tuner_orig_freq     = gCwCfg.freq_10hz;
    s_tuner_orig_rit      = gCwCfg.rit_10hz;
    gTrxState.scan_active = false;
    GUI_SelectNextDisplay(DISPLAY_TUNER);
}

/* ---- Apply current CW RX settings to BK4829 & Start Goertzel Audio DSP -- */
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
    CW_RxDspStart(gCwCfg.pitch_hz);
    gUpdateDisplay = true;
}

/* ---- Zero-Mute Smooth Live VFO Retune (~40 us SPI, continuous audio!) --- */
static void radio_tune_cw_fast(bool reset_peaks)
{
    const bool fast = CW_RF_TuneRxFast(gCwCfg.freq_10hz,
                                       gCwCfg.rit_en ? gCwCfg.rit_10hz : 0,
                                       gCwCfg.pitch_hz,
                                       gCwCfg.squelch,
                                       gCwCfg.agc_mode,
                                       gCwCfg.xtal_cal);
    if (!fast) {
        s_rx_armed        = false;
        gTrxState.rx_open = (gCwCfg.squelch == 0u);
        CW_DecResetRxBaseline(&gTrxState.dec);
        CW_RxDspStart(gCwCfg.pitch_hz);
        gUpdateDisplay = true;
        return;
    }
    CW_DecClearRxPartial(&gTrxState.dec);
    if (reset_peaks)
        CW_RxDspResetPeaks(&gCwRxDsp);
}

static void step_vfo_by(int32_t delta_10hz, bool fast_blit)
{
    if (delta_10hz == 0)
        return;
    if (gCwCfg.rit_en) {
        int32_t r = (int32_t)gCwCfg.rit_10hz + delta_10hz;
        if (r < -200) r = -200;
        if (r >  200) r =  200;
        if (r == gCwCfg.rit_10hz)
            return;
        gCwCfg.rit_10hz = (int16_t)r;
        radio_tune_cw_fast(false);
    } else {
        const int64_t nf64 = (int64_t)gCwCfg.freq_10hz + (int64_t)delta_10hz;
        if (nf64 < 0)
            return;
        const uint32_t nf = (uint32_t)nf64;
        if (!CW_RF_IsRxValid(nf))
            return;
        gCwCfg.freq_10hz   = nf;
        gCwCfg.active_chan = 0xFFu;
        radio_tune_cw_fast(delta_10hz >= 50 || delta_10hz <= -50);
    }

    if (fast_blit && !gUpdateDisplay) {
        if (gScreenToDisplay == DISPLAY_MAIN)
            UI_TrxBlitHeaderAndMeter();
        else if (gScreenToDisplay == DISPLAY_TUNER)
            UI_TrxBlitTunerLive();
        else
            gUpdateDisplay = true;
    } else {
        gUpdateDisplay = true;
    }
}

/* ---- Brief zero-RF Spot Tone to zero-beat an incoming station ----------- */
static void run_spot_tone(void)
{
    cw_rf_sess_t sess;
    CW_RF_MuteSpeaker();
    CW_RxDspStop();
    CW_RF_CancelRxFade();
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

/* ---- One-Touch Auto-Zero-Beat (snaps VFO to exact CW pitch cleanly!) ---- */
static void run_auto_zero_beat(bool fallback_spot)
{
    if (gCwRxDsp.carrier_hold_ticks > 0u) {
        const int16_t off = gCwRxDsp.held_offset_hz;
        const int32_t d10 = (off >= 0) ? ((off + 5) / 10) : ((off - 5) / 10);
        if (d10 != 0)
            step_vfo_by(d10, false);
        /* Always clear stale held_offset_hz so rapid double-taps never double-jump */
        CW_RxDspResetPeaks(&gCwRxDsp);
        gTrxState.zbt_flash_until_ms = SCHEDULER_NowMs() + 900u;
        gUpdateDisplay = true;
        return;
    }
    if (fallback_spot)
        run_spot_tone();
}

/* ---- +/-16 kHz RF Sub-Band RSSI Panadapter Snapshot --------------------- */
static void run_band_scan(void)
{
    CW_RF_MuteSpeaker();
    CW_RxDspStop();
    CW_RF_CancelRxFade();

    uint32_t start = (gCwCfg.freq_10hz > 1600u) ? (gCwCfg.freq_10hz - 1600u) : 1800000u;
    if (!CW_RF_IsRxValid(start))
        start = 1800000u;
    gTrxState.scan_start_10hz = start;

    CW_RF_BandScan(start, 50u, 64u, gTrxState.scan_rssi);

    uint16_t min_r = 0xFFFFu, max_r = 0u;
    uint8_t  best  = 32u;
    for (uint8_t i = 0u; i < 64u; i++) {
        const uint16_t r = gTrxState.scan_rssi[i];
        if (r < min_r) min_r = r;
        if (r > max_r) { max_r = r; best = i; }
    }
    gTrxState.scan_cursor = (max_r > (uint16_t)(min_r + 10u)) ? best : 32u;
    gTrxState.scan_active = true;

    CW_RxDspStart(gCwCfg.pitch_hz);
    CW_RxDspResetPeaks(&gCwRxDsp);
    if (gTrxState.rx_open)
        CW_RF_SetRxSpeaker(true);
    gUpdateDisplay = true;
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
    if ((int32_t)(now_us - d->deb.last_us) < 1000)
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

/* ---- Manual On-Air / Practice CW TX Session (Zero-Pop Break-In) --------- */
static void run_cw_tx_session(uint8_t initial_raw, bool from_jack)
{
    const uint16_t bkin_ms = CW_GetBreakInMs(gCwCfg.break_in_idx);
    const bool     rf_en   = (bkin_ms > 0u);
    if (!tx_safety_ok(rf_en)) {
        UI_RenderActive();
        return;
    }

    /* Mute PA8 speaker amp BEFORE disabling RX DSP DAC1 -> zero first-key pop! */
    CW_RF_MuteSpeaker();
    CW_RxDspStop();
    CW_RF_CancelRxFade();

    const bool use_jack = from_jack &&
                          (gCwCfg.key_input == CW_KEY_JACK35 || gCwCfg.key_input == CW_KEY_BOTH) &&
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

    /* Enter TX immediately (~3 ms) without a blocking 11.5 ms full-screen LCD blit!
     * Header & TX lines blit 1 line at a time (~1.4 ms) during idle inter-elem gaps. */
    CW_RF_TxBegin(&sess, rf_en, gCwCfg.freq_10hz, gCwCfg.power,
                  gCwCfg.pitch_hz, gCwCfg.sidetone_vol, gCwCfg.xtal_cal, use_jack);

    const uint32_t start_ms = SCHEDULER_NowMs();
    uint32_t last_act_ms    = start_ms;
    uint32_t last_chk_ms    = start_ms;
    uint32_t last_blit_ms   = start_ms;
    uint8_t  tx_blit_mask   = (gScreenToDisplay == DISPLAY_MAIN) ? 0x01u : 0x00u;
    const uint16_t dit_ms   = CWK_DitMs(gCwCfg.keyer.wpm);

    deb_input_t deb;
    deb_input_init(&deb, gCwCfg.key_input, use_jack, initial_raw, CW_RF_NowUs());

    bool aborted = false;
    while (1) {
        const uint32_t now_us = CW_RF_NowUs();
        const uint32_t now_ms = SCHEDULER_NowMs();
        const uint8_t  in     = poll_inputs_debounced(&deb, now_us);
        const uint8_t  cl     = CWK_DebConsumeClosed(&deb.deb);

        cwk_event_t ev;
        const bool kd = CWK_StepEx(&keyer, (in & CW_IN_LEFT) != 0u, (in & CW_IN_RIGHT) != 0u,
                                   (in & CW_IN_PTT) != 0u, cl, now_us, now_ms, &ev);
        CW_RF_TxKeySet(&sess, kd);
        CW_RF_TxService(&sess);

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
            if (!kd && !CW_RF_TxIsRampBusy(&sess)) {
                const KEY_Code_t k = KEYBOARD_Poll();
                if (k != KEY_INVALID &&
                    !((gCwCfg.key_input == CW_KEY_SIDE || gCwCfg.key_input == CW_KEY_BOTH) &&
                      (k == KEY_SIDE1 || k == KEY_SIDE2)))
                {
                    aborted = true;
                    break;
                }
            }
        }

        if (kd || !CWK_IsIdle(&keyer)) {
            last_act_ms = now_ms;
        } else {
            CW_DecTxTick(&gTrxState.dec, now_ms, false);
            if (gTrxState.dec.tx_dirty) {
                gTrxState.dec.tx_dirty = false;
                if (gScreenToDisplay == DISPLAY_MAIN) {
                    UI_TrxBlitTxPrepare();
                    tx_blit_mask |= (uint8_t)((1u << 1) | (1u << 4) | (1u << 5));
                }
            }
            /* Blit at most ONE 1.4 ms ST7565 line per idle gap so paddles stay live */
            if (tx_blit_mask != 0u && !CW_RF_TxIsRampBusy(&sess) && (now_ms - last_blit_ms) >= 8u) {
                last_blit_ms = now_ms;
                if (tx_blit_mask & 0x01u) {
                    tx_blit_mask &= (uint8_t)~0x01u;
                    UI_TrxBlitHeaderOnly();
                } else {
                    for (uint8_t l = 1u; l < 6u; l++) {
                        if (tx_blit_mask & (1u << l)) {
                            tx_blit_mask &= (uint8_t)~(1u << l);
                            UI_TrxBlitTxLine(l);
                            break;
                        }
                    }
                }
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

    CW_RF_MuteSpeaker();
    CW_RxDspStop();
    CW_RF_CancelRxFade();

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
            CW_RF_TxKeySet(&sess, hz > 0u);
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
        CW_RF_TxKeySet(&sess, false);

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

/* ---- Immediate-On-Press Virtual VFO Flywheel (Smooth Zero-Mute Glide) --- */
typedef struct {
    KEY_Code_t key;
    uint32_t   down_ms;
    uint32_t   last_step_ms;
    bool       stepped;
} vfo_flywheel_t;

static bool service_vfo_flywheel(vfo_flywheel_t *fw, uint32_t now_ms, bool enabled, bool fine_tuner)
{
    if (!enabled) {
        fw->key     = KEY_INVALID;
        fw->stepped = false;
        return false;
    }

    const KEY_Code_t k = KEYBOARD_Poll();
    if (k != KEY_UP && k != KEY_DOWN) {
        fw->key     = KEY_INVALID;
        fw->stepped = false;
        return false;
    }

    if (k != fw->key) {
        fw->key          = k;
        fw->down_ms      = now_ms;
        fw->last_step_ms = now_ms;
        fw->stepped      = false;
        return true;
    }

    const int32_t  dir  = (k == KEY_UP) ? 1 : -1;
    const uint32_t base = gCwCfg.rit_en ? 1u
                        : (fine_tuner ? 2u : CW_GetStep10Hz(gCwCfg.step_idx));

    /* Fire first step immediately after 15 ms press debounce (no release wait!) */
    if (!fw->stepped) {
        if ((now_ms - fw->down_ms) >= 15u) {
            fw->stepped      = true;
            fw->last_step_ms = now_ms;
            BACKLIGHT_TurnOn();
            step_vfo_by(dir * (int32_t)base, true);
        }
        return true;
    }

    /* Smooth continuous velocity-ramping VFO glide while held (> 200 ms) */
    const uint32_t held = now_ms - fw->down_ms;
    if (held < 200u)
        return true;

    const uint32_t cadence = gCwCfg.rit_en ? 50u : ((base <= 10u) ? 40u : 85u);
    if ((now_ms - fw->last_step_ms) >= cadence) {
        fw->last_step_ms = now_ms;
        uint32_t mult = 1u;
        if (gCwCfg.rit_en) {
            mult = (held >= 900u) ? 5u : 2u;
        } else if (base <= 10u) {
            if (held >= 1800u)      mult = 5u;
            else if (held >= 900u)  mult = 2u;
        } else {
            if (held >= 1000u)      mult = 4u;
        }
        BACKLIGHT_TurnOn();
        step_vfo_by(dir * (int32_t)(base * mult), true);
    }
    return true;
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
                           bool ignore_up_down, KEY_Code_t *out_key, bool *out_long)
{
    KEY_Code_t k = KEYBOARD_Poll();
    if (ignore_side && (k == KEY_SIDE1 || k == KEY_SIDE2))
        k = KEY_INVALID;
    if (ignore_up_down && (k == KEY_UP || k == KEY_DOWN))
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
    const bool jack_cfg   = (gCwCfg.key_input == CW_KEY_JACK35 || gCwCfg.key_input == CW_KEY_BOTH);
    const bool force_jack = (gCwCfg.key_input == CW_KEY_JACK35);
    cw_rf_sess_t sess;

    memset(&gTrainerUi, 0, sizeof(gTrainerUi));
    MT_Start(&gTrainer, mode, SCHEDULER_NowMs() ^ 0x5A3C19E7u, SCHEDULER_NowMs());
    GUI_SelectNextDisplay(DISPLAY_TRAINER);
    BACKLIGHT_TurnOn();

    /* HARD ZERO RF & ZERO ENTRY POP: mute PA8 BEFORE stopping RX DSP, and keep
     * BK4829 100% OFF (0x0000) unless 3.5 mm JACK35-only mode is selected (in
     * BOTH mode, a 3.5 mm paddle wakes on demand with zero idle 1 kHz pulsing!). */
    CW_RF_MuteSpeaker();
    CW_RxDspStop();
    CW_RF_CancelRxFade();
    CW_RF_LocalBegin(&sess, gCwCfg.sidetone_vol, force_jack);

    deb_input_t deb;
    deb_input_init(&deb, gCwCfg.key_input, force_jack, 0u, CW_RF_NowUs());
    key_fsm_t kf = { .last = KEY_INVALID, .latched = KEY_INVALID };
    uint32_t last_ui_ms       = 0u;
    uint32_t last_key_ms      = 0u;
    uint32_t last_diag_ms     = 0u;
    uint32_t last_batt_ms     = 0u;
    uint32_t last_jack_chk_ms = 0u;
    uint16_t last_gen_cnt     = 0u;
    uint8_t  ui_blit_mask     = 0u;

    UI_RenderActive();

    bool running    = true;
    bool launch_qso = false;
    bool key_held   = true; /* ignore the key press that started this session */
    while (running) {
        const uint32_t now_us = CW_RF_NowUs();
        const uint32_t now_ms = SCHEDULER_NowMs();

        /* On-demand 3.5 mm TRS wake in BOTH mode (including Guided Step 0 & Paddle Check):
         * keeps BK4829 OFF (0x0000) when only SIDE1/2 is used; once touched,
         * stays warm for the full session so MIC_ADC never cold-starts after a
         * 3 s Echo prompt and never glitches REG_64 mid-keying! */
        if (jack_cfg && !force_jack && !deb.jack_armed) {
            if ((now_ms - last_jack_chk_ms) >= 10u) {
                last_jack_chk_ms = now_ms;
                if ((CW_RF_ReadInputsRaw(CW_KEY_JACK35, false, true) & (CW_IN_LEFT | CW_IN_RIGHT)) != 0u) {
                    deb.jack_armed  = true;
                    CW_RF_LocalSetMic(&sess, true);
                    deb.deb.last_us = now_us; /* avoid back-to-back PA10 pulse in same ms */
                }
            }
        }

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
            CW_RF_ReadDiag(deb.jack_armed, &gTrainerUi.hw_diag);
            if (jack_cfg && !deb.jack_armed && gTrainerUi.hw_diag.jack_raw != 0u) {
                deb.jack_armed  = true;
                CW_RF_LocalSetMic(&sess, true);
                deb.deb.last_us = now_us;
            }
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
            if (key_held) {
                const KEY_Code_t k = KEYBOARD_Poll();
                if (k == KEY_INVALID || k == KEY_SIDE1 || k == KEY_SIDE2) key_held = false;
            } else if (poll_key_event(&kf, now_ms, ig_side, false, &key, &is_long)) {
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
                    } else if (gTrainer.choice && key >= KEY_1 && key <= KEY_4) {
                        MT_ActionChoose(&gTrainer, (uint8_t)(key - KEY_1), now_ms);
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

        /* Never block keying with a ~14 ms full-screen SPI LCD blit! Render into
         * framebuffer only when keyer is idle and drip-blit 1 line (~1.4 ms) per
         * loop iteration so 1 kHz paddle polling stays crisp and drift-free. */
        if (!CWK_IsIdle(&gTrainer.keyer)) {
            if (ui_blit_mask != 0u) {
                ui_blit_mask   = 0u;
                gTrainer.dirty = true;
            }
        } else {
            if (gTrainer.dirty && ui_blit_mask == 0u && (now_ms - last_ui_ms) >= 40u) {
                gTrainer.dirty = false;
                last_ui_ms     = now_ms;
                UI_RenderToBuffer();
                ui_blit_mask   = 0xFFu;
            }
            if (ui_blit_mask != 0u)
                (void)UI_BlitNextLine(&ui_blit_mask);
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
    const bool jack_cfg   = (gCwCfg.key_input == CW_KEY_JACK35 || gCwCfg.key_input == CW_KEY_BOTH);
    const bool force_jack = (gCwCfg.key_input == CW_KEY_JACK35);
    cw_rf_sess_t sess;
    cwk_state_t  keyer;
    CWK_Init(&keyer, &gCwCfg.keyer);

    QSO_Start(&gTrainerUi.qso, gCwCfg.train.qso_style, gCwCfg.train.qso_diff,
              SCHEDULER_NowMs() ^ 0x91827364u, SCHEDULER_NowMs());
    gTrainerUi.qso_pat[0] = '\0';
    GUI_SelectNextDisplay(DISPLAY_QSOBOT);
    BACKLIGHT_TurnOn();

    CW_RF_MuteSpeaker();
    CW_RxDspStop();
    CW_RF_CancelRxFade();
    CW_RF_LocalBegin(&sess, gCwCfg.sidetone_vol, force_jack);

    deb_input_t deb;
    deb_input_init(&deb, gCwCfg.key_input, force_jack, 0u, CW_RF_NowUs());
    key_fsm_t kf = { .last = KEY_INVALID, .latched = KEY_INVALID };
    uint8_t  cur_code = 1u, cur_depth = 0u, cur_dahs = 0u;
    uint32_t last_up_ms = 0u, last_ui_ms = 0u, last_key_ms = 0u, last_batt_ms = 0u;
    uint32_t last_jack_chk_ms = 0u;
    uint16_t sk_dit = CWK_DitMs(gCwCfg.keyer.wpm);
    bool     word_gap_sent = true;
    uint8_t  prev_in = 0u;
    uint8_t  ui_blit_mask = 0u;

    UI_RenderActive();

    bool running = true;
    while (running) {
        const uint32_t now_us = CW_RF_NowUs();
        const uint32_t now_ms = SCHEDULER_NowMs();

        if (jack_cfg && !force_jack && !deb.jack_armed) {
            if ((now_ms - last_jack_chk_ms) >= 10u) {
                last_jack_chk_ms = now_ms;
                if ((CW_RF_ReadInputsRaw(CW_KEY_JACK35, false, true) & (CW_IN_LEFT | CW_IN_RIGHT)) != 0u) {
                    deb.jack_armed  = true;
                    CW_RF_LocalSetMic(&sess, true);
                    deb.deb.last_us = now_us;
                }
            }
        }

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
            if (poll_key_event(&kf, now_ms, ig_side, false, &key, &is_long)) {
                BACKLIGHT_TurnOn();
                if (key == KEY_EXIT)       running = false;
                else if (key == KEY_STAR)  QSO_RepeatLast(&gTrainerUi.qso, now_ms);
                else if (key == KEY_0)     QSO_ToggleText(&gTrainerUi.qso);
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

        if (!CWK_IsIdle(&keyer)) {
            if (ui_blit_mask != 0u) {
                ui_blit_mask         = 0u;
                gTrainerUi.qso.dirty = true;
            }
        } else {
            if (gTrainerUi.qso.dirty && ui_blit_mask == 0u && (now_ms - last_ui_ms) >= 40u) {
                gTrainerUi.qso.dirty = false;
                last_ui_ms           = now_ms;
                UI_RenderToBuffer();
                ui_blit_mask         = 0xFFu;
            }
            if (ui_blit_mask != 0u)
                (void)UI_BlitNextLine(&ui_blit_mask);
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
                radio_tune_cw_fast(true);
                (void)CW_StoreSaveSettings();
            }
        }
        gUpdateDisplay = true;
        return;
    }

    if (gTrxState.input_len > 0u) {
        if (key == KEY_MENU) {
            /* Pad remaining digits with 0s and tune immediately */
            while (gTrxState.input_len < 8u)
                gTrxState.input_digits[gTrxState.input_len++] = '0';
            uint32_t f = 0u;
            for (uint8_t i = 0u; i < 8u; i++)
                f = f * 10u + (uint32_t)(gTrxState.input_digits[i] - '0');
            gTrxState.input_len = 0u;
            if (CW_RF_IsRxValid(f)) {
                gCwCfg.freq_10hz   = f;
                gCwCfg.active_chan = 0xFFu;
                radio_tune_cw_fast(true);
                (void)CW_StoreSaveSettings();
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
                radio_tune_cw_fast(false);
                gUpdateDisplay = true;
                return;
            case KEY_7:
                gCwCfg.step_idx = (uint8_t)((gCwCfg.step_idx + 1u) % CW_STEP_COUNT);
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
                run_auto_zero_beat(true);
                return;
            case KEY_STAR:
                toggle_flashlight();
                return;
            case KEY_EXIT:
                run_spot_tone();
                return;
            case KEY_MENU:
                open_cw_tuner();
                return;
            case KEY_UP:
                if (gCwCfg.keyer.wpm < 60u) {
                    gCwCfg.keyer.wpm++;
                    CW_DecTxResetTiming(&gTrxState.dec, gCwCfg.keyer.wpm);
                    gUpdateDisplay = true;
                }
                return;
            case KEY_DOWN:
                if (gCwCfg.keyer.wpm > 5u) {
                    gCwCfg.keyer.wpm--;
                    CW_DecTxResetTiming(&gTrxState.dec, gCwCfg.keyer.wpm);
                    gUpdateDisplay = true;
                }
                return;
            default:
                gUpdateDisplay = true;
                return;
        }
    }

    /* Normal TRX keys */
    if (key == KEY_UP || key == KEY_DOWN) {
        const int32_t dir  = (key == KEY_UP) ? 1 : -1;
        const int32_t step = gCwCfg.rit_en ? (is_long ? 10 : 5)
                                           : (int32_t)(CW_GetStep10Hz(gCwCfg.step_idx) * (is_long ? 10u : 1u));
        step_vfo_by(dir * step, true);
    } else if (key == KEY_STAR) {
        if (is_long) {
            run_auto_zero_beat(false);
        } else {
            (void)CW_DecCycleMargin(&gTrxState.dec);
            gUpdateDisplay = true;
        }
    } else if (key == KEY_EXIT) {
        CW_DecClear(&gTrxState.dec);
        gTrxState.vfo_alert = 0u;
        gUpdateDisplay = true;
    } else if (key == KEY_MENU) {
        if (is_long) { /* one button to practise: hold MENU on the home screen */
            run_trainer_session(MT_MODE_TODAY);
            return;
        }
        UI_MenuOpen();
        GUI_SelectNextDisplay(DISPLAY_MENU);
    }
}

static void handle_tuner_key(KEY_Code_t key, bool is_long)
{
    if (gTrxState.scan_active) {
        if (key == KEY_EXIT) {
            gTrxState.scan_active = false;
            gUpdateDisplay = true;
            return;
        }
        if (key == KEY_UP || key == KEY_DOWN) {
            const int32_t step = is_long ? 4 : 1;
            int32_t c = (int32_t)gTrxState.scan_cursor + ((key == KEY_UP) ? step : -step);
            if (c < 0)  c = 0;
            if (c > 63) c = 63;
            gTrxState.scan_cursor = (uint8_t)c;
            gUpdateDisplay = true;
            return;
        }
        if (key == KEY_MENU || key == KEY_5) {
            const uint32_t nf = gTrxState.scan_start_10hz + (uint32_t)gTrxState.scan_cursor * 50u;
            gTrxState.scan_active = false;
            if (CW_RF_IsRxValid(nf)) {
                gCwCfg.freq_10hz   = nf;
                gCwCfg.active_chan = 0xFFu;
                radio_tune_cw_fast(true);
            }
            gUpdateDisplay = true;
            return;
        }
        if (key == KEY_F) {
            run_band_scan();
            return;
        }
        return;
    }

    switch (key) {
        case KEY_EXIT:
            if (gCwCfg.freq_10hz != s_tuner_orig_freq || gCwCfg.rit_10hz != s_tuner_orig_rit)
                (void)CW_StoreSaveSettings();
            GUI_SelectNextDisplay(DISPLAY_MAIN);
            break;
        case KEY_1: step_vfo_by(-1,   true); break; /* -10 Hz */
        case KEY_3: step_vfo_by( 1,   true); break; /* +10 Hz */
        case KEY_4: step_vfo_by(-10,  true); break; /* -100 Hz */
        case KEY_6: step_vfo_by( 10,  true); break; /* +100 Hz */
        case KEY_7: step_vfo_by(-100, true); break; /* -1 kHz */
        case KEY_9: step_vfo_by( 100, true); break; /* +1 kHz */
        case KEY_2:
        case KEY_8: {
            gCwCfg.rit_en = 1u;
            int32_t r = (int32_t)gCwCfg.rit_10hz + ((key == KEY_8) ? 5 : -5);
            if (r < -200) r = -200;
            if (r >  200) r =  200;
            gCwCfg.rit_10hz = (int16_t)r;
            radio_tune_cw_fast(false);
            gUpdateDisplay = true;
            break;
        }
        case KEY_0:
            gCwCfg.rit_en = gCwCfg.rit_en ? 0u : 1u;
            if (!gCwCfg.rit_en) gCwCfg.rit_10hz = 0;
            radio_tune_cw_fast(false);
            gUpdateDisplay = true;
            break;
        case KEY_5:
        case KEY_MENU:
        case KEY_STAR:
            run_auto_zero_beat(key == KEY_5);
            break;
        case KEY_F:
            run_band_scan();
            break;
        default:
            break;
    }
}

static void handle_screen_key(KEY_Code_t key, bool is_long)
{
    BACKLIGHT_TurnOn();

    if (gScreenToDisplay == DISPLAY_MAIN) {
        handle_trx_key(key, is_long);
        return;
    }
    if (gScreenToDisplay == DISPLAY_TUNER) {
        handle_tuner_key(key, is_long);
        return;
    }

    if (gScreenToDisplay == DISPLAY_HUB) {
        if (key == KEY_EXIT) {
            GUI_SelectNextDisplay(DISPLAY_MAIN);
            return;
        }
        if (key == KEY_UP) {
            gTrxState.hub_cursor = (uint8_t)((gTrxState.hub_cursor + UI_HUB_ITEMS - 1u) % UI_HUB_ITEMS);
            gUpdateDisplay = true;
            return;
        }
        if (key == KEY_DOWN) {
            gTrxState.hub_cursor = (uint8_t)((gTrxState.hub_cursor + 1u) % UI_HUB_ITEMS);
            gUpdateDisplay = true;
            return;
        }
        if (key >= KEY_1 && key <= KEY_9) {
            gTrxState.hub_cursor = (uint8_t)(key - KEY_1);
            key = KEY_MENU;
        }
        if (key == KEY_MENU) {
            switch (gTrxState.hub_cursor) {
                case 0: run_trainer_session(MT_MODE_TODAY); break;
                case 1: run_trainer_session(MT_MODE_GUIDED); break;
                case 2: UI_MenuOpenView(MVIEW_TRAINER_HUB); GUI_SelectNextDisplay(DISPLAY_MENU); break;
                case 3: run_trainer_session(MT_MODE_ECHO); break;
                case 4: run_trainer_session(MT_MODE_GEN); break;
                case 5: run_qsobot_session(); break;
                case 6: run_trainer_session(MT_MODE_FREE); break;
                case 7: gTrainerUi.stats_page = 0u; GUI_SelectNextDisplay(DISPLAY_STATS); break;
                case 8: run_trainer_session(MT_MODE_PADDLE); break;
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
                const bool sq_chg  = (ch->squelch != gCwCfg.squelch);
                gCwCfg.freq_10hz   = ch->freq_10hz;
                gCwCfg.power       = ch->power;
                gCwCfg.squelch     = ch->squelch;
                gCwCfg.active_chan = gTrxState.chan_cursor;
                GUI_SelectNextDisplay(DISPLAY_MAIN);
                if (sq_chg) radio_enter_cw_rx();
                else        radio_tune_cw_fast(true);
                (void)CW_StoreSaveSettings();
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
            gTrainerUi.stats_page = (uint8_t)((gTrainerUi.stats_page + 1u) % 3u);
            gUpdateDisplay = true;
            return;
        }
        if (gTrainerUi.stats_page == 0u) {
            if (key == KEY_MENU) {
                (void)MT_UnlockNextLesson();
                gUpdateDisplay = true;
            }
        } else if (gTrainerUi.stats_page == 1u) {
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
            case MACT_OPEN_TUNER:      open_cw_tuner(); break;
            case MACT_RETURN_MEMORIES: GUI_SelectNextDisplay(DISPLAY_MEMORIES); break;
            case MACT_RF_RECONFIG:     radio_enter_cw_rx(); break;
            case MACT_LCD_RECONFIG:
                CW_StoreSyncDriverShim();
                ST7565_ContrastAndInv();
                BACKLIGHT_TurnOn();
                break;
            case MACT_SPOT_TONE:         run_spot_tone(); break;
            case MACT_TOGGLE_FLASHLIGHT: toggle_flashlight(); break;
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

    key_fsm_t      kf = { .last = KEY_INVALID, .latched = KEY_INVALID };
    vfo_flywheel_t fw = { .key = KEY_INVALID };
    deb_input_t    rx_deb;
    deb_input_init(&rx_deb,
                   (gCwCfg.key_input == CW_KEY_SIDE || gCwCfg.key_input == CW_KEY_BOTH)
                       ? CW_KEY_SIDE : CW_KEY_OFF,
                   false, 0u, CW_RF_NowUs());
    uint32_t last_jack_ms = 0u;
    uint32_t last_fw_ms   = 0u;
    uint32_t last_batt_ms = 0u;

    /* ---- Main Firmware Event Loop ---- */
    for (;;) {
        const uint32_t now_ms = SCHEDULER_NowMs();

        /* Non-blocking RX speaker fade-in (paddles stay live throughout TX->RX!) */
        CW_RF_ServiceRxFade();

        USB_ProtoService();

        if (gUsbCatReq.freq_changed) {
            gUsbCatReq.freq_changed = false;
            radio_tune_cw_fast(true);
            gUpdateDisplay = true;
        }
        if (gUsbCatReq.zbt_pending) {
            gUsbCatReq.zbt_pending = false;
            run_auto_zero_beat(false);
        }
        if (gUsbCatReq.ky_pending && (gScreenToDisplay == DISPLAY_MAIN || gScreenToDisplay == DISPLAY_TUNER)) {
            gUsbCatReq.ky_pending = false;
            run_cw_text_tx(gUsbCatReq.ky_text, false);
            deb_input_init(&rx_deb,
                           (gCwCfg.key_input == CW_KEY_SIDE || gCwCfg.key_input == CW_KEY_BOTH)
                               ? CW_KEY_SIDE : CW_KEY_OFF,
                           false, 0u, CW_RF_NowUs());
            continue;
        }

        const bool on_trx_live = (gScreenToDisplay == DISPLAY_MAIN) ||
                                 (gScreenToDisplay == DISPLAY_TUNER && !gTrxState.scan_active);
        const bool side_is_paddle = (on_trx_live && !gWasFKeyPressed &&
                                     (gCwCfg.key_input == CW_KEY_SIDE || gCwCfg.key_input == CW_KEY_BOTH));

        /* 1 kHz debounced SIDE1/2 + PTT polling in RX -> ~2-5 ms TX break-in! */
        if (on_trx_live && !gWasFKeyPressed && !SerialConfigInProgress()) {
            rx_deb.key_cfg = side_is_paddle ? CW_KEY_SIDE : CW_KEY_OFF;
            const uint8_t trig = poll_inputs_debounced(&rx_deb, CW_RF_NowUs());
            (void)CWK_DebConsumeClosed(&rx_deb.deb);
            if (trig != 0u) {
                run_cw_tx_session(trig, false);
                deb_input_init(&rx_deb, rx_deb.key_cfg, false, 0u, CW_RF_NowUs());
                continue;
            }
        }

        /* 3.5 mm TRS paddle polling (~2 ms) on TRX Home / Pan-Tuner */
        if (on_trx_live && !SerialConfigInProgress() && (now_ms - last_jack_ms) >= 2u) {
            last_jack_ms = now_ms;
            uint8_t trig = 0u;
            if (CW_RF_ServiceJackArm(gCwCfg.key_input, SCHEDULER_GetTick10ms(), &trig)) {
                run_cw_tx_session(trig, true);
                deb_input_init(&rx_deb, rx_deb.key_cfg, false, 0u, CW_RF_NowUs());
                continue;
            }
        }

        /* Immediate-on-press accelerating Virtual VFO flywheel (5 ms cadence) */
        const bool fw_en = (gScreenToDisplay == DISPLAY_MAIN && !gWasFKeyPressed && gTrxState.input_len == 0u) ||
                           (gScreenToDisplay == DISPLAY_TUNER && !gTrxState.scan_active);
        if ((now_ms - last_fw_ms) >= 5u) {
            last_fw_ms = now_ms;
            (void)service_vfo_flywheel(&fw, now_ms, fw_en, gScreenToDisplay == DISPLAY_TUNER);
        }

        if (gNextTimeslice) {
            gNextTimeslice = false;
            BACKLIGHT_Update();

            KEY_Code_t key;
            bool is_long;
            if (poll_key_event(&kf, now_ms, side_is_paddle, fw_en, &key, &is_long)) {
                handle_screen_key(key, is_long);
            }
        }

        /* Continuous 8 ms Goertzel RX audio DSP + noise-immune Morse decoder */
        const bool dsp_new = (!SerialConfigInProgress() && CW_RxDspIsRunning()) ? CW_RxDspPoll() : false;

        if (on_trx_live && !SerialConfigInProgress()) {
            if (!s_rx_armed) {
                s_rx_armed    = true;
                s_rx_poll_ms  = now_ms + 120u; /* 120 ms AGC settle holdoff for CW decoder */
                s_rx_sq_ms    = now_ms + 10u;  /* 10 ms fast RF settle for squelch open */
                s_rx_ui_ms    = now_ms;
                s_rx_last_len = gTrxState.dec.rx_len;
            } else {
                const bool sq_ready = ((int32_t)(now_ms - s_rx_sq_ms) >= 0);
                const bool settled  = ((int32_t)(now_ms - s_rx_poll_ms) >= 0);
                bool fed = false;
                if (CW_RxDspIsRunning()) {
                    if (dsp_new && settled) {
                        const uint16_t rssi = CW_RF_ReadRssi();
                        CW_DecFeedRxTone(&gTrxState.dec, rssi,
                                         gCwRxDsp.tone_snr_hdb, gCwRxDsp.tone_at_pitch, now_ms);
                        fed = true;
                    }
                } else if (settled && (int32_t)(now_ms - s_rx_poll_ms) >= 5) {
                    s_rx_poll_ms = now_ms;
                    const uint16_t rssi = CW_RF_ReadRssi();
                    CW_DecFeedRxRssi(&gTrxState.dec, rssi, now_ms);
                    fed = true;
                }

                /* Poll squelch as soon as RF locks (~10 ms on full RX entry, immediate on
                 * fast VFO retune) so incoming CW transmissions are never clipped! */
                if (fed || (dsp_new && sq_ready)) {
                    const bool sq_open = CW_RF_PollSquelch(gCwCfg.squelch, gCwCfg.freq_10hz);
                    if (sq_open != gTrxState.rx_open) {
                        gTrxState.rx_open = sq_open;
                        CW_RF_SetRxSpeaker(sq_open);
                        CW_RF_SetGreenLed(sq_open);
                    }
                }

                if (fed) {
                    if (!gUpdateDisplay && fw.key == KEY_INVALID) {
                        if (gScreenToDisplay == DISPLAY_MAIN) {
                            const bool new_char  = (gTrxState.dec.rx_len != s_rx_last_len);
                            const bool meter_due = (now_ms - s_rx_ui_ms) >= 55u;
                            if (new_char || (gTrxState.dec.rx_dirty && (now_ms - s_rx_ui_ms) >= 35u) || meter_due) {
                                s_rx_last_len          = gTrxState.dec.rx_len;
                                gTrxState.dec.rx_dirty = false;
                                s_rx_ui_ms             = now_ms;
                                UI_TrxBlitRxPartial();
                            }
                        } else if (gScreenToDisplay == DISPLAY_TUNER && (now_ms - s_rx_ui_ms) >= 55u) {
                            s_rx_ui_ms = now_ms;
                            UI_TrxBlitTunerLive();
                        }
                    }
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
