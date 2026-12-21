#include "ui/ui_trx.h"
#include "ui/helper.h"

#include <string.h>

#include "cw/cw_rf.h"
#include "cw/cw_rx_dsp.h"
#include "cw/cw_storage.h"
#include "driver/keyboard.h"
#include "driver/st7565.h"
#include "external/printf/printf.h"
#include "misc.h"
#include "scheduler.h"
#include "trainer/cw_corpora.h"
#include "trainer/morse_trainer.h"

trx_ui_state_t gTrxState;

static const char *step_short_label(uint8_t idx)
{
    static const char kShort[CW_STEP_COUNT][5] = {
        "10H", "20H", "50H", "100H", "250H", "500H", "1K", "2.5K", "5K", "12.5"
    };
    return kShort[(idx < CW_STEP_COUNT) ? idx : 2u];
}

static void draw_header(void)
{
    static const char kPwr[7][3] = { "L1", "L2", "L3", "L4", "L5", "M", "H" };
    char buf[18];

    memset(gFrameBuffer[0], 0, LCD_WIDTH);

    if (gTrxState.input_len > 0u) {
        uint8_t o = 0u;
        for (uint8_t i = 0u; i < 8u && o < sizeof(buf) - 1u; i++) {
            if (i == 3u) buf[o++] = '.';
            buf[o++] = (i < gTrxState.input_len) ? gTrxState.input_digits[i] : '-';
        }
        buf[o] = '\0';
        UI_PrintStringSmallBold(buf, 0u, 0u, 0u);
    } else {
        const uint32_t f = gCwCfg.freq_10hz;
        sprintf(buf, "%3u.%05u", (unsigned)(f / 100000u), (unsigned)(f % 100000u));
        UI_PrintStringSmallBold(buf, 0u, 0u, 0u);
    }

    const uint8_t pwr = (gCwCfg.power < 7u) ? gCwCfg.power : 0u;
    sprintf(buf, "%2uW %s", (unsigned)gCwCfg.keyer.wpm, kPwr[pwr]);
    GUI_DisplaySmallest(buf, 68u, 1u, false, true);

    const bool zbt_flash = (gTrxState.zbt_flash_until_ms != 0u &&
                            (int32_t)(gTrxState.zbt_flash_until_ms - SCHEDULER_NowMs()) > 0);
    const char *badge = "CW";
    if (gTrxState.vfo_alert == 1u)       badge = "TOT";
    else if (gTrxState.vfo_alert == 2u)  badge = "TXL";
    else if (gTrxState.vfo_alert == 3u)  badge = "BAT";
    else if (gTrxState.spot_active)      badge = "SPT";
    else if (gTrxState.in_tx)            badge = "TX";
    else if (CW_GetBreakInMs(gCwCfg.break_in_idx) == 0u) badge = "PRAC";
    else if (zbt_flash)                  badge = "LOCK";
    else if (gTrxState.dec.rx_down)      badge = "RX*";
    else if (gCwRxDsp.zero_beat_lock)    badge = "ZBT";
    else if (gCwCfg.rit_en)              badge = "RIT";

    const uint8_t blen = (uint8_t)strlen(badge);
    const uint8_t bx   = (uint8_t)(127u - blen * 4u);
    GUI_DisplaySmallestInverse(badge, bx, 0u, false, true, 127u);
}

static void draw_meter_row(void)
{
    static const uint8_t kBarMask[7] = { 0x00u, 0x40u, 0x60u, 0x70u, 0x78u, 0x7Cu, 0x7Eu };
    const cw_dec_t *dec = &gTrxState.dec;
    char buf[12];
    uint8_t *const line = gFrameBuffer[1];
    memset(line, 0, LCD_WIDTH);

    if (gTrxState.in_tx) {
        GUI_DisplaySmallest("KEY ", 1u, 9u, false, true);
    } else if (dec->rx_inited) {
        const int16_t dbm = CW_RF_RssiToDbm(dec->rx_rssi_hdb, gCwCfg.freq_10hz);
        sprintf(buf, "%4d", (int)dbm);
        GUI_DisplaySmallest(buf, 1u, 9u, false, true);
    } else {
        GUI_DisplaySmallest("--- ", 1u, 9u, false, true);
    }

    const bool use_cwt = (!gTrxState.in_tx && (CW_RxDspIsRunning() || dec->rx_audio_mode));
    if (gTrxState.in_tx) {
        line[18] = 0x3Eu;
        line[65] = 0x3Eu;
        for (uint8_t x = 19u; x <= 64u; x++)
            line[x] |= 0x1Cu;
    } else if (use_cwt) {
        /* Elecraft-style 13-bin live CWT audio zero-beat bar (x=21..62, bin 6 = x 41..42) */
        line[20] = 0x3Eu;
        line[63] = 0x3Eu;
        for (uint8_t x = 21u; x <= 62u; x += 2u)
            line[x] = 0x40u;

        /* Center target pitch crosshair markers (top bit0 + bottom bit7) */
        line[41] |= 0x81u;
        line[42] |= 0x81u;
        if (gCwRxDsp.zero_beat_lock) {
            line[40] |= 0x81u;
            line[43] |= 0x81u;
        }

        for (uint8_t b = 0u; b < CW_DSP_BINS; b++) {
            const uint8_t x  = (uint8_t)(23u + b * 3u);
            const uint8_t lv = (gCwRxDsp.bars[b] > 15u) ? 15u : gCwRxDsp.bars[b];
            const uint8_t h  = (uint8_t)((lv * 6u + 7u) / 15u);
            if (h > 0u) {
                line[x]      |= kBarMask[h];
                line[x + 1u] |= kBarMask[h];
            }
            const uint8_t pk = (gCwRxDsp.peak_bars[b] > 15u) ? 15u : gCwRxDsp.peak_bars[b];
            const uint8_t ph = (uint8_t)((pk * 6u + 7u) / 15u);
            if (ph > h && ph >= 1u) {
                const uint8_t bit = (uint8_t)(1u << (7u - ph));
                line[x]      |= bit;
                line[x + 1u] |= bit;
            }
        }
    } else {
        /* Fallback classic RX RSSI signal meter + adaptive threshold cursor */
        line[18] = 0x3Eu;
        line[65] = 0x3Eu;
        for (uint8_t x = 19u; x <= 64u; x++) {
            if ((x & 1u) == 0u)
                line[x] = 0x40u;
        }
        if (dec->rx_inited) {
            const int32_t base_hdb = (dec->rx_noise_q8 >> 8) - 6;
            int32_t sig_px = (int32_t)dec->rx_rssi_hdb - base_hdb;
            int32_t thr_px = (int32_t)dec->rx_thr_hdb  - base_hdb;
            if (sig_px < 0)  sig_px = 0;
            if (sig_px > 45) sig_px = 45;
            if (thr_px < 1)  thr_px = 1;
            if (thr_px > 44) thr_px = 44;
            for (int32_t i = 0; i <= sig_px; i++)
                line[19 + i] |= 0x1Cu;
            line[19 + thr_px] = 0x7Fu;
        }
    }

    sprintf(buf, "R%2u", (unsigned)CW_DecGetRxWpm(dec));
    GUI_DisplaySmallest(buf, 67u, 9u, false, true);

    const char *pat = (gTrxState.in_tx || dec->tx_pat[0] != '\0') ? dec->tx_pat : dec->rx_pat;
    if (pat[0] != '\0') {
        UI_PrintStringSmallBold(pat, 83u, 0u, 1u);
    } else if (!gTrxState.in_tx && gCwRxDsp.carrier_hold_ticks > 0u) {
        if (gCwRxDsp.zero_beat_lock) {
            GUI_DisplaySmallestInverse("ZERO!", 84u, 1u, false, true, 107u);
        } else {
            const int16_t off = gCwRxDsp.held_offset_hz;
            sprintf(buf, "%+dH%c", (int)off, (off > 0) ? '>' : '<');
            GUI_DisplaySmallest(buf, 83u, 9u, false, true);
        }
    } else if (gCwCfg.rit_en) {
        const int16_t hz = (int16_t)(gCwCfg.rit_10hz * 10);
        sprintf(buf, "%+dH", (int)hz);
        GUI_DisplaySmallest(buf, 85u, 9u, false, true);
    }
}

static void draw_text_pane(uint8_t top_line, const char *tag, const char *text, uint8_t len)
{
    char row[CW_DEC_LINE_CHARS + 1u];
    memset(gFrameBuffer[top_line],      0, LCD_WIDTH);
    memset(gFrameBuffer[top_line + 1u], 0, LCD_WIDTH);

    GUI_DisplaySmallestInverse(tag, 2u, top_line, false, true, 10u);
    gFrameBuffer[top_line + 1u][5] = 0x3Eu;

    if (len > 0u) {
        const uint8_t n0 = (len > CW_DEC_LINE_CHARS) ? CW_DEC_LINE_CHARS : len;
        memcpy(row, text, n0);
        row[n0] = '\0';
        UI_PrintStringSmallNormal(row, 13u, 0u, top_line);

        if (len > CW_DEC_LINE_CHARS) {
            uint8_t n1 = (uint8_t)(len - CW_DEC_LINE_CHARS);
            if (n1 > CW_DEC_LINE_CHARS) n1 = CW_DEC_LINE_CHARS;
            memcpy(row, text + CW_DEC_LINE_CHARS, n1);
            row[n1] = '\0';
            UI_PrintStringSmallNormal(row, 13u, 0u, (uint8_t)(top_line + 1u));
        }
    }
}

static void draw_footer(void)
{
    static const char kMode[5][4] = { "STR", "IMA", "IMB", "ULT", "NSQ" };
    static const char kKey[4][4]  = { "OFF", "3.5", "SID", "BTH" };
    char buf[14];

    memset(gFrameBuffer[6], 0, LCD_WIDTH);
    UI_DrawHLine(0u, 48u, LCD_WIDTH, true);

    if (gWasFKeyPressed) {
        GUI_DisplaySmallest("1:HB 2:MM 3:CH 6:RT 0:ZB M:TN", 1u, 50u, false, true);
        return;
    }

    if (gCwCfg.pitch_hz >= 1000u)
        strcpy(buf, "1.0K");
    else
        sprintf(buf, "%uH", (unsigned)gCwCfg.pitch_hz);
    GUI_DisplaySmallest(buf, 1u, 50u, false, true);

    const uint8_t m = (gCwCfg.keyer.mode < 5u) ? gCwCfg.keyer.mode : 2u;
    const uint8_t k = (gCwCfg.key_input  < 4u) ? gCwCfg.key_input  : 3u;
    GUI_DisplaySmallest(kMode[m], 19u, 50u, false, true);
    GUI_DisplaySmallest(kKey[k],  33u, 50u, false, true);

    const uint8_t margin = CW_DecGetMarginDb(&gTrxState.dec);
    sprintf(buf, margin >= 10u ? "*+%u" : "*+%ud", (unsigned)margin);
    GUI_DisplaySmallest(buf, 47u, 50u, false, true);

    const uint16_t bk = CW_GetBreakInMs(gCwCfg.break_in_idx);
    if (bk == 0u)        strcpy(buf, "PRAC");
    else if (bk >= 1000u) sprintf(buf, "B%u.%u", (unsigned)(bk / 1000u), (unsigned)((bk % 1000u) / 100u));
    else                 sprintf(buf, "B%3u", (unsigned)bk);
    GUI_DisplaySmallest(buf, 67u, 50u, false, true);

    GUI_DisplaySmallest(step_short_label(gCwCfg.step_idx), 87u, 50u, false, true);

    if (gCwCfg.active_chan < CW_CHAN_COUNT)
        sprintf(buf, "C%02u", (unsigned)(gCwCfg.active_chan + 1u));
    else
        strcpy(buf, "VFO");
    GUI_DisplaySmallestInverse(buf, 113u, 6u, false, true, 127u);
}

void UI_TrxRender(void)
{
    const bool is_prac = (CW_GetBreakInMs(gCwCfg.break_in_idx) == 0u);
    UI_DrawStatusBar("CW TRX", gTrxState.in_tx ? (is_prac ? "PRAC" : "TX RF") : (is_prac ? "NO RF" : "RX"),
                     gWasFKeyPressed);
    draw_header();
    draw_meter_row();
    draw_text_pane(2u, "RX", gTrxState.dec.rx_text, gTrxState.dec.rx_len);
    draw_text_pane(4u, "TX", gTrxState.dec.tx_text, gTrxState.dec.tx_len);
    draw_footer();
}

void UI_TrxBlitHeaderOnly(void)
{
    draw_header();
    ST7565_BlitLine(0u);
}

void UI_TrxBlitHeaderAndMeter(void)
{
    draw_header();
    draw_meter_row();
    ST7565_BlitLine(0u);
    ST7565_BlitLine(1u);
}

void UI_TrxBlitRxPartial(void)
{
    draw_header();
    draw_meter_row();
    draw_text_pane(2u, "RX", gTrxState.dec.rx_text, gTrxState.dec.rx_len);
    ST7565_BlitLine(0u);
    ST7565_BlitLine(1u);
    ST7565_BlitLine(2u);
    ST7565_BlitLine(3u);
}

void UI_TrxBlitTxPrepare(void)
{
    draw_meter_row();
    draw_text_pane(4u, "TX", gTrxState.dec.tx_text, gTrxState.dec.tx_len);
}

void UI_TrxBlitTxLine(uint8_t line)
{
    if (line < FRAME_LINES)
        ST7565_BlitLine(line);
}

void UI_TrxBlitTxPartial(void)
{
    UI_TrxBlitTxPrepare();
    ST7565_BlitLine(1u);
    ST7565_BlitLine(4u);
    ST7565_BlitLine(5u);
}

/* ---- Live CW Audio Pan-Tuner & +/-16 kHz Band-Scan (F+MENU) ------------- */
static void draw_tuner_body(void)
{
    char buf[34];

    for (uint8_t l = 0u; l < 6u; l++)
        memset(gFrameBuffer[l], 0, LCD_WIDTH);

    if (gTrxState.scan_active) {
        const uint8_t  cur = (gTrxState.scan_cursor < 64u) ? gTrxState.scan_cursor : 32u;
        const uint32_t cf  = gTrxState.scan_start_10hz + (uint32_t)cur * 50u;
        sprintf(buf, "%3u.%05u", (unsigned)(cf / 100000u), (unsigned)(cf % 100000u));
        UI_PrintStringSmallBold(buf, 0u, 0u, 0u);

        const int16_t dbm = CW_RF_RssiToDbm(gTrxState.scan_rssi[cur], cf);
        sprintf(buf, "%4ddBm", (int)dbm);
        GUI_DisplaySmallest(buf, 96u, 1u, false, true);

        uint16_t min_r = 0xFFFFu, max_r = 0u;
        for (uint8_t i = 0u; i < 64u; i++) {
            const uint16_t r = gTrxState.scan_rssi[i];
            if (r < min_r) min_r = r;
            if (r > max_r) max_r = r;
        }
        uint16_t span = (max_r > min_r) ? (uint16_t)(max_r - min_r) : 0u;
        if (span < 20u) span = 20u; /* >= 10 dB full-scale so flat noise stays low */

        UI_DrawHLine(0u, 38u, LCD_WIDTH, true);
        for (uint8_t i = 0u; i < 64u; i++) {
            const uint16_t d = (gTrxState.scan_rssi[i] > min_r)
                             ? (uint16_t)(gTrxState.scan_rssi[i] - min_r) : 0u;
            uint8_t h = (uint8_t)(((uint32_t)d * 26u) / span);
            if (h > 26u) h = 26u;
            if (h > 0u)
                UI_FillRect((uint8_t)(i * 2u), (uint8_t)(38u - h), 2u, h, true);
        }

        /* Crisp movable frequency cursor above the selected carrier bar */
        const uint8_t cx = (uint8_t)(cur * 2u);
        const uint16_t cd = (gTrxState.scan_rssi[cur] > min_r)
                          ? (uint16_t)(gTrxState.scan_rssi[cur] - min_r) : 0u;
        uint8_t ch = (uint8_t)(((uint32_t)cd * 26u) / span);
        if (ch > 26u) ch = 26u;
        const uint8_t top_y = (uint8_t)(38u - ch);
        if (cx > 0u)  UI_SetPixel((uint8_t)(cx - 1u), 8u, true);
        UI_SetPixel(cx, 8u, true);
        UI_SetPixel((uint8_t)(cx + 1u), 8u, true);
        if (cx + 2u < LCD_WIDTH) UI_SetPixel((uint8_t)(cx + 2u), 8u, true);
        UI_SetPixel(cx, 9u, true);
        UI_SetPixel((uint8_t)(cx + 1u), 9u, true);
        for (uint8_t y = 11u; y + 1u < top_y; y += 2u)
            UI_SetPixel(cx, y, true);
        /* Bottom tick underneath baseline */
        UI_SetPixel(cx, 39u, true);
        UI_SetPixel((uint8_t)(cx + 1u), 39u, true);

        GUI_DisplaySmallest("-16K", 1u, 41u, false, true);
        GUI_DisplaySmallest("500HZ/BIN", 44u, 41u, false, true);
        GUI_DisplaySmallest("+16K", 111u, 41u, false, true);
        return;
    }

    /* Live 13-bin Audio Passband Pan-Tuner */
    const uint32_t f = gCwCfg.freq_10hz;
    sprintf(buf, "%3u.%05u", (unsigned)(f / 100000u), (unsigned)(f % 100000u));
    UI_PrintStringSmallBold(buf, 0u, 0u, 0u);

    if (gCwRxDsp.zero_beat_lock) {
        GUI_DisplaySmallestInverse("ZERO-BEAT", 90u, 0u, false, true, 127u);
    } else if (gCwRxDsp.carrier_hold_ticks > 0u) {
        sprintf(buf, "%+4dHZ", (int)gCwRxDsp.held_offset_hz);
        GUI_DisplaySmallestInverse(buf, 96u, 0u, false, true, 127u);
    } else {
        GUI_DisplaySmallest("NO CARR", 96u, 1u, false, true);
    }

    /* Left telemetry column (x=1..17) */
    if (gTrxState.dec.rx_inited) {
        const int16_t dbm = CW_RF_RssiToDbm(gTrxState.dec.rx_rssi_hdb, f);
        sprintf(buf, "%4d", (int)dbm);
        GUI_DisplaySmallest(buf, 1u, 11u, false, true);
    } else {
        GUI_DisplaySmallest("----", 1u, 11u, false, true);
    }
    GUI_DisplaySmallest("SNR", 3u, 21u, false, true);
    sprintf(buf, "%2ud", (unsigned)(gCwRxDsp.peak_snr_hdb / 2u));
    GUI_DisplaySmallest(buf, 3u, 29u, false, true);

    /* Right telemetry column (x=111..127) */
    if (gCwCfg.pitch_hz >= 1000u) strcpy(buf, "1.0K");
    else sprintf(buf, "%uH", (unsigned)gCwCfg.pitch_hz);
    GUI_DisplaySmallest(buf, 111u, 11u, false, true);
    GUI_DisplaySmallest("STP", 113u, 21u, false, true);
    GUI_DisplaySmallest(step_short_label(gCwCfg.step_idx), 111u, 29u, false, true);

    /* 13-bin x 7 px audio spectrum (x=19..109, center bin 6 = x 61..66) */
    UI_DrawHLine(18u, 38u, 92u, true);
    for (uint8_t y = 10u; y < 38u; y += 3u) {
        UI_SetPixel(60u, y, true);
        UI_SetPixel(67u, y, true);
    }
    /* Center pitch chevron at top */
    UI_DrawHLine(61u, 8u, 6u, true);
    UI_DrawHLine(62u, 9u, 4u, true);
    UI_DrawHLine(63u, 10u, 2u, true);

    for (uint8_t b = 0u; b < CW_DSP_BINS; b++) {
        const uint8_t x  = (uint8_t)(19u + b * 7u);
        const uint8_t lv = (gCwRxDsp.bars[b] > 15u) ? 15u : gCwRxDsp.bars[b];
        const uint8_t pk = (gCwRxDsp.peak_bars[b] > 15u) ? 15u : gCwRxDsp.peak_bars[b];
        const uint8_t h  = (uint8_t)((lv * 25u + 7u) / 15u);
        const uint8_t ph = (uint8_t)((pk * 25u + 7u) / 15u);
        if (h > 0u)
            UI_FillRect(x, (uint8_t)(38u - h), 6u, h, true);
        if (ph > h && ph >= 2u)
            UI_DrawHLine(x, (uint8_t)(38u - ph), 6u, true);
    }

    /* Line 5: live zero-beat guidance or scale */
    if (gCwRxDsp.zero_beat_lock) {
        GUI_DisplaySmallest("*** LOCKED ON PITCH ***", 18u, 41u, false, true);
    } else if (gCwRxDsp.carrier_hold_ticks > 0u) {
        const int16_t off = gCwRxDsp.held_offset_hz;
        if (off > 0)
            sprintf(buf, "TUNE UP +%dHZ >>  5:AUTO", (int)off);
        else
            sprintf(buf, "<< TUNE DN %dHZ  5:AUTO", (int)off);
        GUI_DisplaySmallest(buf, 8u, 41u, false, true);
    } else {
        GUI_DisplaySmallest("-450", 17u, 41u, false, true);
        if (gCwCfg.rit_en) {
            sprintf(buf, "RIT %+dH", (int)(gCwCfg.rit_10hz * 10));
            GUI_DisplaySmallest(buf, 48u, 41u, false, true);
        } else {
            sprintf(buf, "%uHZ", (unsigned)gCwCfg.pitch_hz);
            GUI_DisplaySmallest(buf, 54u, 41u, false, true);
        }
        GUI_DisplaySmallest("+450", 95u, 41u, false, true);
    }
}

void UI_TrxRenderTuner(void)
{
    const char *tag = gTrxState.scan_active ? "32KHZ"
                    : (gCwRxDsp.zero_beat_lock ? "LOCK"
                    : (gCwRxDsp.carrier_hold_ticks > 0u ? "CARR" : "VFO"));
    UI_DrawStatusBar(gTrxState.scan_active ? "BAND SCN" : "CW TUNER", tag, false);
    draw_tuner_body();
    memset(gFrameBuffer[6], 0, LCD_WIDTH);
    UI_DrawHLine(0u, 48u, LCD_WIDTH, true);
    if (gTrxState.scan_active)
        GUI_DisplaySmallest("U/D:CUR M:TUNE F:SC E:BACK", 1u, 50u, false, true);
    else
        GUI_DisplaySmallest("1/3:10 4/6:100 5:ZB F:SCN", 1u, 50u, false, true);
}

void UI_TrxBlitTunerLive(void)
{
    draw_tuner_body();
    for (uint8_t l = 0u; l < 6u; l++)
        ST7565_BlitLine(l);
}

/* ---- Quick Mode Hub (F+1) ----------------------------------------------- */
void UI_TrxRenderHub(void)
{
    static const char *const kHubItems[UI_HUB_ITEMS] = {
        "1 Today",
        "2 Guided Course",
        "3 Koch Trainer",
        "4 Echo Trainer",
        "5 CW Generator",
        "6 QSO Bot",
        "7 Free Keyer",
        "8 Progress/Stat",
        "9 Paddle Check"
    };
    static const char *const kCourseTag[5] = { "M32", "LCW", "CWA", "LIC", "CST" };
    static const char *const kQsoTag[3]    = { "STD", "SOT", "CNT" };

    UI_DrawStatusBar("MODE HUB", "NO RF", false);
    UI_DisplayClear();

    const uint8_t total = UI_HUB_ITEMS;
    const uint8_t vis   = 5u;
    uint8_t cur = gTrxState.hub_cursor;
    if (cur >= total) cur = 0u;
    uint8_t top = (cur >= vis) ? (uint8_t)(cur - vis + 1u) : 0u;

    const uint8_t c = (gCwCfg.train.course < CW_COURSE_COUNT) ? gCwCfg.train.course : 0u;

    for (uint8_t i = 0u; i < vis && (top + i) < total; i++) {
        const uint8_t idx = (uint8_t)(top + i);
        const bool sel = (idx == cur);
        char right[8] = "";
        switch (idx) {
            case 0: strcpy(right, "8 MIN"); break;
            case 1:
                if ((gCwProg.once & CW_ONCE_EXPLORE) == 0u) strcpy(right, "GO!");
                else sprintf(right, "L%02u", (unsigned)gCwProg.lesson[c]);
                break;
            case 2: strcpy(right, kCourseTag[c]); break;
            case 3:
            case 4: sprintf(right, "%2uW", (unsigned)gCwCfg.train.listen_wpm); break;
            case 5: strcpy(right, kQsoTag[gCwCfg.train.qso_style % 3u]); break;
            case 6: sprintf(right, "%2uW", (unsigned)gCwCfg.keyer.wpm); break;
            case 7: sprintf(right, "%2u%%", (unsigned)MT_GetWindowPct()); break;
            case 8: strcpy(right, "TST"); break;
        }
        UI_PrintStringSmallNormal(kHubItems[idx], 2u, 0u, i);
        const uint8_t rw = (uint8_t)(strlen(right) * 4u);
        GUI_DisplaySmallest(right, (uint8_t)(122u - rw), (uint8_t)(i * 8u + 1u), false, true);
        if (sel)
            UI_InvertRect(1u, (uint8_t)(i * 8u), 123u, 8u);
    }
    UI_DrawScrollbar(1u, 39u, top, vis, total);
    UI_DrawFooter("1-9/M:START", "E:TRX");
}

/* ---- CW Memories Quick Popup (F+2) -------------------------------------- */
static void expand_mem_preview(const char *src, char *dst, size_t cap)
{
    size_t o = 0u;
    const char *call = gCwCfg.my_call[0] ? gCwCfg.my_call : "N0CALL";
    for (const char *p = src; *p && o + 1u < cap; ) {
        if (strncmp(p, "{CALL}", 6u) == 0) {
            for (const char *c = call; *c && o + 1u < cap; c++)
                dst[o++] = *c;
            p += 6u;
        } else {
            dst[o++] = *p++;
        }
    }
    dst[o] = '\0';
}

void UI_TrxRenderMemories(void)
{
    UI_DrawStatusBar("CW MEM", CW_GetBreakInMs(gCwCfg.break_in_idx) ? "TX" : "PRAC", false);
    UI_DisplayClear();

    const uint8_t vis = 5u;
    uint8_t cur = gTrxState.mem_cursor;
    if (cur >= CW_MEM_COUNT) cur = 0u;
    uint8_t top = (cur >= vis) ? (uint8_t)(cur - vis + 1u) : 0u;

    for (uint8_t i = 0u; i < vis && (top + i) < CW_MEM_COUNT; i++) {
        const uint8_t idx = (uint8_t)(top + i);
        char exp[20], line[20];
        const char tag = (idx < 2u && gCwCfg.mem_repeat_s > 0u) ? 'R' : 'M';
        if (gCwCfg.memories[idx][0])
            expand_mem_preview(gCwCfg.memories[idx], exp, sizeof(exp));
        else
            strcpy(exp, "(empty)");
        sprintf(line, "%c%u:%.14s", tag, (unsigned)(idx + 1u), exp);
        UI_PrintStringSmallNormal(line, 2u, 0u, i);
        if (idx == cur)
            UI_InvertRect(1u, (uint8_t)(i * 8u), 123u, 8u);
    }
    UI_DrawScrollbar(1u, 39u, top, vis, CW_MEM_COUNT);
    UI_DrawFooter("1-8/M:TX *:EDIT", "E:BACK");
}

/* ---- CW Band / Channel Picker (F+3) ------------------------------------- */
void UI_TrxRenderChannels(void)
{
    UI_DrawStatusBar("CW CHANS", "PRESET", false);
    UI_DisplayClear();

    const uint8_t vis = 5u;
    uint8_t cur = gTrxState.chan_cursor;
    if (cur >= CW_CHAN_COUNT) cur = 0u;
    uint8_t top = (cur >= vis) ? (uint8_t)(cur - vis + 1u) : 0u;

    for (uint8_t i = 0u; i < vis && (top + i) < CW_CHAN_COUNT; i++) {
        const uint8_t idx = (uint8_t)(top + i);
        const cw_channel_t *ch = &gCwCfg.channels[idx];
        char line[16];
        if (ch->freq_10hz > 0u) {
            sprintf(line, "%02u %3u.%03u",
                    (unsigned)(idx + 1u),
                    (unsigned)(ch->freq_10hz / 100000u),
                    (unsigned)((ch->freq_10hz / 100u) % 1000u));
            UI_PrintStringSmallNormal(line, 2u, 0u, i);
            if (ch->name[0]) {
                const uint8_t nw = (uint8_t)(strlen(ch->name) * 4u);
                GUI_DisplaySmallest(ch->name, (uint8_t)(122u - nw), (uint8_t)(i * 8u + 1u), false, true);
            }
        } else {
            sprintf(line, "%02u (empty)", (unsigned)(idx + 1u));
            UI_PrintStringSmallNormal(line, 2u, 0u, i);
        }
        if (idx == cur)
            UI_InvertRect(1u, (uint8_t)(i * 8u), 123u, 8u);
    }
    UI_DrawScrollbar(1u, 39u, top, vis, CW_CHAN_COUNT);
    UI_DrawFooter("M:TUNE *:SAVE", "E:BACK");
}
