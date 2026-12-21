#include "cw/cw_decoder.h"
#include "cw/morse_tables.h"

#include <string.h>

#define CW_RX_DEBOUNCE_RSSI_MS 10u
#define CW_RX_DEBOUNCE_TONE_MS 8u    /* 2 consecutive 8 ms Goertzel frames */
#define CW_RX_MIN_MARK_MS      18u   /* rejects sub-18 ms noise spikes */
#define CW_RX_COLD_MIN_MARK_MS 26u   /* stricter first-mark width from cold silence */
#define CW_RX_MAX_MARK_MS      1500u
#define CW_RX_DIT_MIN_MS       20u   /* 60 WPM */
#define CW_RX_DIT_MAX_MS       240u  /*  5 WPM */
#define CW_RX_HYST_HDB         4u    /* 2.0 dB hysteresis */
#define CW_RX_REACQ_MS         3000u

static const uint8_t kMarginDb[5] = { 3u, 4u, 6u, 8u, 12u };

static void buf_append_char(char *buf, uint8_t *len, char c,
                            cw_dec_serial_cb_t cb, bool is_tx)
{
    if (c == ' ') {
        if (*len == 0u || buf[*len - 1u] == ' ')
            return;
        if (*len == CW_DEC_LINE_CHARS) {
            if (cb) cb(is_tx, ' ');
            return;
        }
    }
    if (*len >= CW_DEC_BUF_CHARS) {
        memmove(buf, buf + CW_DEC_LINE_CHARS, CW_DEC_LINE_CHARS);
        *len = CW_DEC_LINE_CHARS;
        if (c == ' ') {
            buf[*len] = '\0';
            if (cb) cb(is_tx, ' ');
            return;
        }
    }
    buf[(*len)++] = c;
    buf[*len] = '\0';
    if (cb)
        cb(is_tx, c);
}

static void buf_append_sym(char *buf, uint8_t *len, uint8_t sym,
                           cw_dec_serial_cb_t cb, bool is_tx)
{
    if (sym == 0u) {
        buf_append_char(buf, len, '?', cb, is_tx);
        return;
    }
    if (sym == ' ') {
        buf_append_char(buf, len, ' ', cb, is_tx);
        return;
    }
    char lbl[6];
    const uint8_t n = MORSE_Label(sym, lbl, sizeof(lbl));
    for (uint8_t i = 0u; i < n; i++)
        buf_append_char(buf, len, lbl[i], cb, is_tx);
}

static void rx_clear_sym(cw_dec_t *d)
{
    d->rx_code   = 1u;
    d->rx_depth  = 0u;
    d->rx_pat[0] = '\0';
}

static void tx_clear_sym(cw_dec_t *d)
{
    d->tx_code   = 1u;
    d->tx_depth  = 0u;
    d->tx_dahs   = 0u;
    d->tx_pat[0] = '\0';
}

void CW_DecInit(cw_dec_t *d, uint8_t tx_wpm)
{
    memset(d, 0, sizeof(*d));
    d->rx_margin_idx = 2u; /* +6 dB default: clean noise immunity */
    const uint8_t w = (tx_wpm >= 5u && tx_wpm <= 60u) ? tx_wpm : 18u;
    d->rx_dit_ms = (uint16_t)(1200u / w);
    d->tx_dit_ms = (uint16_t)(1200u / w);
    rx_clear_sym(d);
    tx_clear_sym(d);
    d->rx_gap_stage = 2u;
    d->tx_gap_stage = 2u;
    d->rx_dirty = true;
    d->tx_dirty = true;
}

void CW_DecSetSerialCb(cw_dec_t *d, cw_dec_serial_cb_t cb)
{
    d->serial_cb = cb;
}

void CW_DecClear(cw_dec_t *d)
{
    d->rx_len             = 0u;
    d->rx_text[0]         = '\0';
    d->tx_len             = 0u;
    d->tx_text[0]         = '\0';
    rx_clear_sym(d);
    tx_clear_sym(d);
    d->rx_gap_stage       = 2u;
    d->tx_gap_stage       = 2u;
    d->rx_inited          = false;
    d->rx_down            = false;
    d->rx_cand            = false;
    d->rx_marks_seen      = 0u;
    d->rx_dev_q8          = 0;
    d->rx_tone_peak_q8    = 0;
    d->rx_mark_max_excess = 0u;
    d->rx_dirty           = true;
    d->tx_dirty           = true;
}

void CW_DecResetRxBaseline(cw_dec_t *d)
{
    d->rx_inited          = false;
    d->rx_down            = false;
    d->rx_cand            = false;
    d->rx_marks_seen      = 0u;
    d->rx_dev_q8          = 0;
    d->rx_tone_peak_q8    = 0;
    d->rx_mark_max_excess = 0u;
    rx_clear_sym(d);
    d->rx_gap_stage       = 2u;
    d->rx_dirty           = true;
}

void CW_DecClearRxPartial(cw_dec_t *d)
{
    d->rx_down            = false;
    d->rx_cand            = false;
    d->rx_mark_max_excess = 0u;
    rx_clear_sym(d);
    d->rx_gap_stage       = 2u;
    d->rx_dirty           = true;
}

uint8_t CW_DecCycleMargin(cw_dec_t *d)
{
    d->rx_margin_idx = (uint8_t)((d->rx_margin_idx + 1u) % 5u);
    d->rx_dirty = true;
    return kMarginDb[d->rx_margin_idx];
}

uint8_t CW_DecGetMarginDb(const cw_dec_t *d)
{
    return kMarginDb[(d->rx_margin_idx < 5u) ? d->rx_margin_idx : 2u];
}

uint8_t CW_DecGetRxWpm(const cw_dec_t *d)
{
    if (d->rx_dit_ms == 0u)
        return 18u;
    uint32_t w = (1200u + (uint32_t)(d->rx_dit_ms >> 1)) / (uint32_t)d->rx_dit_ms;
    if (w < 5u)  w = 5u;
    if (w > 60u) w = 60u;
    return (uint8_t)w;
}

bool CW_DecRxRecentlyActive(const cw_dec_t *d, uint32_t now_ms, uint32_t window_ms)
{
    if (d->rx_down || d->rx_depth > 0u)
        return true;
    if (d->rx_last_act_ms == 0u)
        return false;
    return (uint32_t)(now_ms - d->rx_last_act_ms) < window_ms;
}

static void rx_commit_char(cw_dec_t *d)
{
    if (d->rx_depth == 0u)
        return;
    const uint8_t sym = (d->rx_depth <= CW_DEC_MAX_DEPTH) ? MORSE_Decode(d->rx_code) : 0u;
    /* Suppress garbage '?' when not locked onto a genuine CW station */
    if (sym == 0u && d->rx_marks_seen < 3u) {
        rx_clear_sym(d);
        d->rx_dirty = true;
        return;
    }
    buf_append_sym(d->rx_text, &d->rx_len, sym, d->serial_cb, false);
    rx_clear_sym(d);
    d->rx_dirty = true;
}

static void rx_add_mark(cw_dec_t *d, uint32_t dur_ms)
{
    const uint32_t min_ms = (d->rx_marks_seen == 0u) ? CW_RX_COLD_MIN_MARK_MS : CW_RX_MIN_MARK_MS;
    if (dur_ms < min_ms) {
        d->rx_mark_max_excess = 0u;
        return;
    }
    if (dur_ms > CW_RX_MAX_MARK_MS) {
        /* Continuous unkeyed carrier or tuning sweep: never pollute RX text with '?' */
        rx_clear_sym(d);
        d->rx_mark_max_excess = 0u;
        d->rx_dirty = true;
        return;
    }

    /* Cold-acquisition confidence gate: a solitary marginal noise bump barely
     * grazing threshold (+0..+1.5 dB excess) from idle silence is rejected. */
    if (d->rx_marks_seen == 0u && d->rx_depth == 0u && d->rx_mark_max_excess < 4u) {
        d->rx_mark_max_excess = 0u;
        return;
    }
    d->rx_mark_max_excess = 0u;

    const bool is_dah = (dur_ms * 10u >= (uint32_t)d->rx_dit_ms * 19u);
    uint32_t est = is_dah ? ((dur_ms + 1u) / 3u) : dur_ms;
    if (est < CW_RX_DIT_MIN_MS) est = CW_RX_DIT_MIN_MS;
    if (est > CW_RX_DIT_MAX_MS) est = CW_RX_DIT_MAX_MS;

    if (d->rx_marks_seen < 4u) {
        if (dur_ms < ((uint32_t)d->rx_dit_ms * 65u) / 100u)
            d->rx_dit_ms = (uint16_t)est;
        else
            d->rx_dit_ms = (uint16_t)(((uint32_t)d->rx_dit_ms + est + 1u) >> 1);
        d->rx_marks_seen++;
    } else {
        const uint32_t lo = ((uint32_t)d->rx_dit_ms * 3u) >> 2;
        const uint32_t hi = ((uint32_t)d->rx_dit_ms * 5u) >> 2;
        if (est < lo) est = lo;
        if (est > hi) est = hi;
        d->rx_dit_ms = (uint16_t)(((uint32_t)d->rx_dit_ms * 3u + est + 2u) >> 2);
    }

    if (d->rx_depth < CW_DEC_MAX_DEPTH) {
        d->rx_pat[d->rx_depth++] = is_dah ? '-' : '.';
        d->rx_pat[d->rx_depth]   = '\0';
        d->rx_code = (uint8_t)((d->rx_code << 1) | (is_dah ? 1u : 0u));
    } else {
        d->rx_depth = CW_DEC_MAX_DEPTH + 1u;
    }
    d->rx_dirty = true;
}

static void rx_service_gap(cw_dec_t *d, uint32_t now_ms)
{
    if (d->rx_down)
        return;
    const uint32_t gap = now_ms - d->rx_edge_ms;
    if (d->rx_gap_stage == 0u && gap >= ((uint32_t)d->rx_dit_ms * 22u) / 10u) {
        rx_commit_char(d);
        d->rx_gap_stage = 1u;
    }
    if (d->rx_gap_stage == 1u && gap >= ((uint32_t)d->rx_dit_ms * 55u) / 10u) {
        d->rx_gap_stage = 2u;
    }
    if (gap >= CW_RX_REACQ_MS)
        d->rx_marks_seen = 0u;
}

static void rx_accept_edge(cw_dec_t *d, bool down, uint32_t at_ms)
{
    if (down) {
        rx_service_gap(d, at_ms);
        if (d->rx_gap_stage >= 2u && d->rx_len > 0u)
            buf_append_char(d->rx_text, &d->rx_len, ' ', d->serial_cb, false);
        d->rx_down            = true;
        d->rx_edge_ms         = at_ms;
        d->rx_last_act_ms     = at_ms ? at_ms : 1u;
        d->rx_dirty           = true;
    } else {
        const uint32_t mark = at_ms - d->rx_edge_ms;
        d->rx_down          = false;
        d->rx_edge_ms       = at_ms;
        d->rx_gap_stage     = 0u;
        d->rx_last_act_ms   = at_ms ? at_ms : 1u;
        rx_add_mark(d, mark);
    }
}

static uint16_t rssi_median3(cw_dec_t *d, uint16_t raw_rssi_hdb)
{
    d->rx_samples[d->rx_sample_idx] = raw_rssi_hdb;
    if (++d->rx_sample_idx >= 3u)
        d->rx_sample_idx = 0u;
    const uint16_t a = d->rx_samples[0], b = d->rx_samples[1], c = d->rx_samples[2];
    return (a > b) ? ((b > c) ? b : ((a > c) ? c : a))
                   : ((a > c) ? a : ((b > c) ? c : b));
}

void CW_DecFeedRxRssi(cw_dec_t *d, uint16_t raw_rssi_hdb, uint32_t now_ms)
{
    d->rx_audio_mode = false;
    if (!d->rx_inited) {
        d->rx_inited          = true;
        d->rx_samples[0]      = raw_rssi_hdb;
        d->rx_samples[1]      = raw_rssi_hdb;
        d->rx_samples[2]      = raw_rssi_hdb;
        d->rx_sample_idx      = 0u;
        d->rx_rssi_hdb        = raw_rssi_hdb;
        d->rx_noise_q8        = (int32_t)raw_rssi_hdb << 8;
        d->rx_dev_q8          = 2 << 8; /* 1 dB initial spread estimate */
        d->rx_peak_q8         = d->rx_noise_q8;
        d->rx_thr_hdb         = (uint16_t)(raw_rssi_hdb + (uint16_t)CW_DecGetMarginDb(d) * 2u);
        d->rx_edge_ms         = now_ms;
        d->rx_cand_ms         = now_ms;
        d->rx_mark_max_excess = 0u;
        d->rx_dirty           = true;
        return;
    }

    const uint16_t med = rssi_median3(d, raw_rssi_hdb);
    d->rx_rssi_hdb = med;

    const int32_t noise_hdb  = d->rx_noise_q8 >> 8;
    const int32_t dev_hdb    = d->rx_dev_q8   >> 8;
    const int32_t peak_hdb   = d->rx_peak_q8  >> 8;
    const int32_t margin_hdb = (int32_t)CW_DecGetMarginDb(d) * 2;
    /* Variance-adaptive floor: stays cleanly above stationary noisy static */
    const int32_t noise_guard = (dev_hdb * 5) / 2 + 4;
    const int32_t eff_margin  = (noise_guard > margin_hdb) ? noise_guard : margin_hdb;
    const int32_t thr_floor   = noise_hdb + eff_margin;
    const int32_t thr_mid     = noise_hdb + (((peak_hdb - noise_hdb) * 45) / 100);
    const int32_t thr_hdb     = (thr_mid > thr_floor) ? thr_mid : thr_floor;
    d->rx_thr_hdb = (thr_hdb > 0) ? (uint16_t)thr_hdb : 0u;

    const int32_t decision = d->rx_down ? (thr_hdb - (int32_t)CW_RX_HYST_HDB) : thr_hdb;
    const bool    raw_on   = ((int32_t)med >= decision);

    if (d->rx_down && raw_on && (now_ms - d->rx_edge_ms) > CW_RX_MAX_MARK_MS) {
        rx_clear_sym(d);
        d->rx_noise_q8        = (int32_t)med << 8;
        d->rx_peak_q8         = d->rx_noise_q8;
        d->rx_down            = false;
        d->rx_cand            = false;
        d->rx_edge_ms         = now_ms;
        d->rx_cand_ms         = now_ms;
        d->rx_gap_stage       = 2u;
        d->rx_mark_max_excess = 0u;
        d->rx_dirty           = true;
        return;
    }

    const int32_t med_q8 = (int32_t)med << 8;
    if (raw_on && (int32_t)med > thr_floor) {
        const uint16_t exc = (uint16_t)((int32_t)med - thr_floor);
        if (exc > d->rx_mark_max_excess)
            d->rx_mark_max_excess = exc;
    }

    if (d->rx_down && raw_on) {
        if (med_q8 > d->rx_peak_q8)
            d->rx_peak_q8 += (med_q8 - d->rx_peak_q8) >> 2;
        else
            d->rx_peak_q8 += (med_q8 - d->rx_peak_q8) >> 5;
    } else if (!d->rx_down && !raw_on) {
        /* Symmetric idle noise-floor tracking (avoids downward-percentile bias) */
        const int32_t err_q8 = med_q8 - d->rx_noise_q8;
        d->rx_noise_q8 += err_q8 >> 5;
        const int32_t abs_err = (err_q8 < 0) ? -err_q8 : err_q8;
        d->rx_dev_q8 += (abs_err - d->rx_dev_q8) >> 5;
        if (d->rx_dev_q8 > (24 << 8))
            d->rx_dev_q8 = 24 << 8;
        if (d->rx_peak_q8 > d->rx_noise_q8)
            d->rx_peak_q8 -= (d->rx_peak_q8 - d->rx_noise_q8 + 127) >> 7;
    }

    if (raw_on == d->rx_down) {
        d->rx_cand    = raw_on;
        d->rx_cand_ms = now_ms;
    } else if (raw_on != d->rx_cand) {
        d->rx_cand    = raw_on;
        d->rx_cand_ms = now_ms;
    } else if ((now_ms - d->rx_cand_ms) >= CW_RX_DEBOUNCE_RSSI_MS) {
        rx_accept_edge(d, raw_on, d->rx_cand_ms);
        d->rx_cand_ms = now_ms;
    }

    rx_service_gap(d, now_ms);
}

void CW_DecFeedRxTone(cw_dec_t *d, uint16_t raw_rssi_hdb,
                      uint16_t tone_snr_hdb, bool tone_valid, uint32_t now_ms)
{
    d->rx_audio_mode = true;
    if (!d->rx_inited) {
        d->rx_inited          = true;
        d->rx_samples[0]      = raw_rssi_hdb;
        d->rx_samples[1]      = raw_rssi_hdb;
        d->rx_samples[2]      = raw_rssi_hdb;
        d->rx_sample_idx      = 0u;
        d->rx_rssi_hdb        = raw_rssi_hdb;
        d->rx_noise_q8        = (int32_t)raw_rssi_hdb << 8;
        d->rx_dev_q8          = 2 << 8;
        d->rx_peak_q8         = d->rx_noise_q8;
        d->rx_tone_peak_q8    = 0;
        d->rx_thr_hdb         = (uint16_t)(raw_rssi_hdb + (uint16_t)CW_DecGetMarginDb(d) * 2u);
        d->rx_edge_ms         = now_ms;
        d->rx_cand_ms         = now_ms;
        d->rx_mark_max_excess = 0u;
        d->rx_dirty           = true;
        return;
    }

    /* Maintain clean median RSSI & baseline for S-meter & CAT SM0 */
    const uint16_t med = rssi_median3(d, raw_rssi_hdb);
    d->rx_rssi_hdb = med;
    const int32_t med_q8 = (int32_t)med << 8;
    if (!d->rx_down)
        d->rx_noise_q8 += (med_q8 - d->rx_noise_q8) >> 5;

    /* Narrowband Goertzel tone-SNR thresholding:
     * Stationary white/pink noise sits near 0..4 hdb (0..2 dB), while a real CW
     * tone at pitch_hz punches to +14..+60 hdb (+7..+30 dB). */
    const int32_t margin_hdb = (int32_t)CW_DecGetMarginDb(d) * 2 + 4; /* +5..+14 dB */
    const int32_t thr_floor  = (margin_hdb < 12) ? 12 : margin_hdb;
    const int32_t peak_hdb   = d->rx_tone_peak_q8 >> 8;
    const int32_t thr_mid    = (peak_hdb * 42) / 100;
    const int32_t thr_hdb    = (thr_mid > thr_floor) ? thr_mid : thr_floor;
    d->rx_thr_hdb = (uint16_t)((d->rx_noise_q8 >> 8) + (int32_t)CW_DecGetMarginDb(d) * 2);

    const int32_t decision = d->rx_down ? (thr_hdb - (int32_t)CW_RX_HYST_HDB) : thr_hdb;
    const bool    raw_on   = tone_valid && ((int32_t)tone_snr_hdb >= decision);

    if (d->rx_down && raw_on && (now_ms - d->rx_edge_ms) > CW_RX_MAX_MARK_MS) {
        /* Unkeyed CW test carrier > 1.5 s: clear quietly without printing '?' */
        rx_clear_sym(d);
        d->rx_down            = false;
        d->rx_cand            = false;
        d->rx_edge_ms         = now_ms;
        d->rx_cand_ms         = now_ms;
        d->rx_gap_stage       = 2u;
        d->rx_mark_max_excess = 0u;
        d->rx_dirty           = true;
        return;
    }

    const int32_t snr_q8 = (int32_t)tone_snr_hdb << 8;
    if (raw_on && (int32_t)tone_snr_hdb > thr_floor) {
        const uint16_t exc = (uint16_t)((int32_t)tone_snr_hdb - thr_floor);
        if (exc > d->rx_mark_max_excess)
            d->rx_mark_max_excess = exc;
    }

    if (d->rx_down && raw_on) {
        if (snr_q8 > d->rx_tone_peak_q8)
            d->rx_tone_peak_q8 += (snr_q8 - d->rx_tone_peak_q8) >> 2;
        else
            d->rx_tone_peak_q8 += (snr_q8 - d->rx_tone_peak_q8) >> 4;
    } else if (!d->rx_down && !raw_on) {
        if (d->rx_tone_peak_q8 > 0)
            d->rx_tone_peak_q8 -= (d->rx_tone_peak_q8 + 63) >> 6;
    }

    if (raw_on == d->rx_down) {
        d->rx_cand    = raw_on;
        d->rx_cand_ms = now_ms;
    } else if (raw_on != d->rx_cand) {
        d->rx_cand    = raw_on;
        d->rx_cand_ms = now_ms;
    } else if ((now_ms - d->rx_cand_ms) >= CW_RX_DEBOUNCE_TONE_MS) {
        rx_accept_edge(d, raw_on, d->rx_cand_ms);
        d->rx_cand_ms = now_ms;
    }

    rx_service_gap(d, now_ms);
}

void CW_DecTxResetTiming(cw_dec_t *d, uint8_t wpm)
{
    const uint8_t w = (wpm >= 5u && wpm <= 60u) ? wpm : 18u;
    d->tx_dit_ms = (uint16_t)(1200u / w);
}

static void tx_erase_last_word(cw_dec_t *d)
{
    while (d->tx_len > 0u && d->tx_text[d->tx_len - 1u] == ' ')
        d->tx_len--;
    while (d->tx_len > 0u && d->tx_text[d->tx_len - 1u] != ' ')
        d->tx_len--;
    d->tx_text[d->tx_len] = '\0';
    d->tx_dirty = true;
}

static void tx_commit_char(cw_dec_t *d)
{
    if (d->tx_depth == 0u)
        return;
    /* >= 10 dits clears all TX text; >= 7 dits (<ERR>/<HH>) erases previous word */
    if (d->tx_depth >= 10u && d->tx_dahs == 0u) {
        d->tx_len     = 0u;
        d->tx_text[0] = '\0';
        d->tx_dirty   = true;
    } else if (d->tx_depth >= 7u && d->tx_dahs == 0u) {
        tx_erase_last_word(d);
    } else {
        const uint8_t sym = (d->tx_depth <= CW_DEC_MAX_DEPTH) ? MORSE_Decode(d->tx_code) : 0u;
        buf_append_sym(d->tx_text, &d->tx_len, sym, d->serial_cb, true);
    }
    tx_clear_sym(d);
    d->tx_dirty  = true;
}

void CW_DecTxElem(cw_dec_t *d, bool is_dah, uint32_t now_ms, uint16_t dit_ms)
{
    if (dit_ms >= CW_RX_DIT_MIN_MS && dit_ms <= CW_RX_DIT_MAX_MS)
        d->tx_dit_ms = dit_ms;
    if (d->tx_gap_stage >= 2u && d->tx_len > 0u)
        buf_append_char(d->tx_text, &d->tx_len, ' ', d->serial_cb, true);
    d->tx_gap_stage  = 0u;
    d->tx_last_up_ms = now_ms;
    if (is_dah && d->tx_dahs < 255u)
        d->tx_dahs++;
    if (d->tx_depth < CW_DEC_MAX_DEPTH) {
        d->tx_pat[d->tx_depth] = is_dah ? '-' : '.';
        d->tx_pat[d->tx_depth + 1u] = '\0';
        d->tx_code = (uint8_t)((d->tx_code << 1) | (is_dah ? 1u : 0u));
    }
    if (d->tx_depth < 255u)
        d->tx_depth++;
    d->tx_dirty = true;
}

void CW_DecTxMark(cw_dec_t *d, uint32_t mark_ms, uint32_t now_ms, uint16_t nom_dit_ms)
{
    if (mark_ms < CW_RX_MIN_MARK_MS)
        return;
    if (d->tx_dit_ms < CW_RX_DIT_MIN_MS || d->tx_dit_ms > CW_RX_DIT_MAX_MS)
        d->tx_dit_ms = (nom_dit_ms >= CW_RX_DIT_MIN_MS && nom_dit_ms <= CW_RX_DIT_MAX_MS) ? nom_dit_ms : 60u;

    const bool is_dah = (mark_ms * 10u >= (uint32_t)d->tx_dit_ms * 19u);
    uint32_t est = is_dah ? ((mark_ms + 1u) / 3u) : mark_ms;
    if (est < CW_RX_DIT_MIN_MS) est = CW_RX_DIT_MIN_MS;
    if (est > CW_RX_DIT_MAX_MS) est = CW_RX_DIT_MAX_MS;
    const uint32_t lo = ((uint32_t)d->tx_dit_ms * 3u) >> 2;
    const uint32_t hi = ((uint32_t)d->tx_dit_ms * 5u) >> 2;
    if (est < lo) est = lo;
    if (est > hi) est = hi;
    d->tx_dit_ms = (uint16_t)(((uint32_t)d->tx_dit_ms * 3u + est + 2u) >> 2);

    CW_DecTxElem(d, is_dah, now_ms, d->tx_dit_ms);
}

void CW_DecTxTick(cw_dec_t *d, uint32_t now_ms, bool key_down)
{
    if (key_down) {
        d->tx_last_up_ms = now_ms;
        return;
    }
    const uint32_t gap = now_ms - d->tx_last_up_ms;
    if (d->tx_gap_stage == 0u && gap >= ((uint32_t)d->tx_dit_ms * 22u) / 10u) {
        tx_commit_char(d);
        d->tx_gap_stage = 1u;
    }
    if (d->tx_gap_stage == 1u && gap >= ((uint32_t)d->tx_dit_ms * 55u) / 10u) {
        d->tx_gap_stage = 2u;
    }
}

void CW_DecTxFlush(cw_dec_t *d)
{
    tx_commit_char(d);
    d->tx_gap_stage = 2u;
}

void CW_DecTxSym(cw_dec_t *d, uint8_t sym)
{
    tx_commit_char(d);
    if (sym == ' ') {
        buf_append_char(d->tx_text, &d->tx_len, ' ', d->serial_cb, true);
        d->tx_gap_stage = 2u;
    } else if (MORSE_Index(sym) >= 0) {
        buf_append_sym(d->tx_text, &d->tx_len, sym, d->serial_cb, true);
        d->tx_gap_stage = 1u;
    }
    d->tx_dirty = true;
}
