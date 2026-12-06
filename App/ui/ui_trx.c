#include "ui/ui_trx.h"
#include "ui/helper.h"

#include <string.h>

#include "cw/cw_rf.h"
#include "cw/cw_storage.h"
#include "driver/keyboard.h"
#include "driver/st7565.h"
#include "external/printf/printf.h"
#include "misc.h"
#include "trainer/cw_corpora.h"
#include "trainer/morse_trainer.h"

trx_ui_state_t gTrxState;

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

    const char *badge = "CW";
    if (gTrxState.vfo_alert == 1u)       badge = "TOT";
    else if (gTrxState.vfo_alert == 2u)  badge = "TXL";
    else if (gTrxState.vfo_alert == 3u)  badge = "BAT";
    else if (gTrxState.spot_active)      badge = "SPT";
    else if (gTrxState.in_tx)            badge = "TX";
    else if (CW_GetBreakInMs(gCwCfg.break_in_idx) == 0u) badge = "PRAC";
    else if (gTrxState.dec.rx_down)      badge = "RX*";
    else if (gCwCfg.rit_en)              badge = "RIT";

    const uint8_t blen = (uint8_t)strlen(badge);
    const uint8_t bx   = (uint8_t)(127u - blen * 4u);
    GUI_DisplaySmallestInverse(badge, bx, 0u, false, true, 127u);
}

static void draw_meter_row(void)
{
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

    /* Live RX signal meter (x=19..66) + adaptive threshold cursor */
    line[18] = 0x3Eu;
    line[67] = 0x3Eu;
    for (uint8_t x = 19u; x <= 66u; x++) {
        if ((x & 1u) == 0u)
            line[x] = 0x40u;
    }

    if (gTrxState.in_tx) {
        for (uint8_t x = 19u; x <= 66u; x++)
            line[x] |= 0x1Cu;
    } else if (dec->rx_inited) {
        const int32_t base_hdb = (dec->rx_noise_q8 >> 8) - 6;
        int32_t sig_px = (int32_t)dec->rx_rssi_hdb - base_hdb;
        int32_t thr_px = (int32_t)dec->rx_thr_hdb  - base_hdb;
        if (sig_px < 0)  sig_px = 0;
        if (sig_px > 47) sig_px = 47;
        if (thr_px < 1)  thr_px = 1;
        if (thr_px > 46) thr_px = 46;
        for (int32_t i = 0; i <= sig_px; i++)
            line[19 + i] |= 0x1Cu;
        line[19 + thr_px] = 0x7Fu;
    }

    sprintf(buf, "R%2u", (unsigned)CW_DecGetRxWpm(dec));
    GUI_DisplaySmallest(buf, 70u, 9u, false, true);

    const char *pat = (gTrxState.in_tx || dec->tx_pat[0] != '\0') ? dec->tx_pat : dec->rx_pat;
    if (pat[0] != '\0') {
        UI_PrintStringSmallBold(pat, 84u, 0u, 1u);
    } else if (gCwCfg.rit_en) {
        const int16_t hz = (int16_t)(gCwCfg.rit_10hz * 10);
        sprintf(buf, "%+dH", (int)hz);
        GUI_DisplaySmallest(buf, 86u, 9u, false, true);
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
        GUI_DisplaySmallest("1:HB 2:MM 3:CH 4:PR 6:RT 0:SP", 1u, 50u, false, true);
        return;
    }

    if (gCwCfg.pitch_hz >= 1000u)
        strcpy(buf, "1.0K");
    else
        sprintf(buf, "%uH", (unsigned)gCwCfg.pitch_hz);
    GUI_DisplaySmallest(buf, 1u, 50u, false, true);

    const uint8_t m = (gCwCfg.keyer.mode < 5u) ? gCwCfg.keyer.mode : 2u;
    const uint8_t k = (gCwCfg.key_input  < 4u) ? gCwCfg.key_input  : 3u;
    GUI_DisplaySmallest(kMode[m], 20u, 50u, false, true);
    GUI_DisplaySmallest(kKey[k],  35u, 50u, false, true);

    const uint8_t margin = CW_DecGetMarginDb(&gTrxState.dec);
    sprintf(buf, margin >= 10u ? "*+%u" : "*+%ud", (unsigned)margin);
    GUI_DisplaySmallest(buf, 50u, 50u, false, true);

    const uint16_t bk = CW_GetBreakInMs(gCwCfg.break_in_idx);
    if (bk == 0u)        strcpy(buf, "PRAC");
    else if (bk >= 1000u) sprintf(buf, "B%u.%u", (unsigned)(bk / 1000u), (unsigned)((bk % 1000u) / 100u));
    else                 sprintf(buf, "B%3u", (unsigned)bk);
    GUI_DisplaySmallest(buf, 74u, 50u, false, true);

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

void UI_TrxBlitTxPartial(void)
{
    draw_meter_row();
    draw_text_pane(4u, "TX", gTrxState.dec.tx_text, gTrxState.dec.tx_len);
    ST7565_BlitLine(1u);
    ST7565_BlitLine(4u);
    ST7565_BlitLine(5u);
}

/* ---- Quick Mode Hub (F+1) ----------------------------------------------- */
void UI_TrxRenderHub(void)
{
    static const char *const kHubItems[8] = {
        "1 Guided Course",
        "2 Koch Trainer",
        "3 Echo Trainer",
        "4 CW Generator",
        "5 QSO Bot",
        "6 Free Keyer",
        "7 Progress/Stat",
        "8 Paddle Check"
    };
    static const char *const kCourseTag[5] = { "M32", "LCW", "CWA", "LIC", "CST" };
    static const char *const kQsoTag[3]    = { "STD", "SOT", "CNT" };

    UI_DrawStatusBar("MODE HUB", "NO RF", false);
    UI_DisplayClear();

    const uint8_t total = 8u;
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
            case 0:
                if ((gCwProg.once & CW_ONCE_EXPLORE) == 0u) strcpy(right, "GO!");
                else sprintf(right, "L%02u", (unsigned)gCwProg.lesson[c]);
                break;
            case 1: strcpy(right, kCourseTag[c]); break;
            case 2: sprintf(right, "%2uW", (unsigned)gCwCfg.train.listen_wpm); break;
            case 3: sprintf(right, "%2uW", (unsigned)gCwCfg.train.listen_wpm); break;
            case 4: strcpy(right, kQsoTag[gCwCfg.train.qso_style % 3u]); break;
            case 5: sprintf(right, "%2uW", (unsigned)gCwCfg.keyer.wpm); break;
            case 6: sprintf(right, "%2u%%", (unsigned)MT_GetWindowPct()); break;
            case 7: strcpy(right, "TST"); break;
        }
        UI_PrintStringSmallNormal(kHubItems[idx], 2u, 0u, i);
        const uint8_t rw = (uint8_t)(strlen(right) * 4u);
        GUI_DisplaySmallest(right, (uint8_t)(122u - rw), (uint8_t)(i * 8u + 1u), false, true);
        if (sel)
            UI_InvertRect(1u, (uint8_t)(i * 8u), 123u, 8u);
    }
    UI_DrawScrollbar(1u, 39u, top, vis, total);
    UI_DrawFooter("1-8/M:START", "E:TRX");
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
