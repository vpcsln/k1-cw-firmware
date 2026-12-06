#include "trainer/morse_player.h"
#include "cw/morse_tables.h"

#include <string.h>

void MPLAY_Init(mplay_t *p)
{
    memset(p, 0, sizeof(*p));
    p->base_pitch_hz = 700u;
    p->dit_ms        = 60u;
    p->dah_ms        = 180u;
    p->elem_gap_ms   = 60u;
    p->char_gap_ms   = 180u;
    p->word_gap_ms   = 420u;
}

void MPLAY_Stop(mplay_t *p)
{
    p->state            = MPLAY_IDLE;
    p->out_tone_hz      = 0u;
    p->sym_just_started = false;
    p->finished_flag    = false;
}

uint16_t MPLAY_ApplyToneShift(uint16_t pitch_hz, uint8_t tone_shift)
{
    if (tone_shift == 1u)
        return (uint16_t)(((uint32_t)pitch_hz * 18u + 8u) / 17u);
    if (tone_shift == 2u)
        return (uint16_t)(((uint32_t)pitch_hz * 17u + 9u) / 18u);
    return pitch_hz;
}

uint8_t MPLAY_CalcEffWpm(uint8_t listen_wpm, uint8_t pace_wpm,
                         bool manual_spacing, uint8_t ics_dits, uint8_t iws_dits)
{
    if (listen_wpm < 5u)  listen_wpm = 5u;
    if (listen_wpm > 60u) listen_wpm = 60u;
    if (!manual_spacing) {
        if (pace_wpm < 5u) pace_wpm = 5u;
        return (pace_wpm < listen_wpm) ? pace_wpm : listen_wpm;
    }
    if (ics_dits < 3u) ics_dits = 3u;
    if (iws_dits < (uint8_t)(ics_dits + 4u)) iws_dits = (uint8_t)(ics_dits + 4u);
    const uint32_t dit_ms = 1200u / (uint32_t)listen_wpm;
    const uint32_t paris_ms = 31u * dit_ms + 4u * (uint32_t)ics_dits * dit_ms + (uint32_t)iws_dits * dit_ms;
    if (paris_ms == 0u) return listen_wpm;
    uint32_t eff = (60000u + paris_ms / 2u) / paris_ms;
    if (eff < 2u) eff = 2u;
    if (eff > listen_wpm) eff = listen_wpm;
    return (uint8_t)eff;
}

void MPLAY_SetTiming(mplay_t *p, uint8_t listen_wpm, uint8_t pace_wpm,
                     bool manual_spacing, uint8_t ics_dits, uint8_t iws_dits,
                     uint8_t override_ics_mode, uint16_t pitch_hz, uint8_t tone_shift)
{
    if (listen_wpm < 5u)  listen_wpm = 5u;
    if (listen_wpm > 60u) listen_wpm = 60u;
    if (pace_wpm < 5u)    pace_wpm   = 5u;
    if (pace_wpm > listen_wpm) pace_wpm = listen_wpm;

    const uint32_t dit = (1200u + listen_wpm / 2u) / (uint32_t)listen_wpm;
    p->dit_ms        = dit;
    p->dah_ms        = 3u * dit;
    p->elem_gap_ms   = dit;
    p->base_pitch_hz = (pitch_hz >= 300u && pitch_hz <= 1200u) ? pitch_hz : 700u;
    p->tone_shift    = tone_shift;

    if (manual_spacing) {
        if (ics_dits < 3u) ics_dits = 3u;
        if (iws_dits < (uint8_t)(ics_dits + 4u))
            iws_dits = (uint8_t)(ics_dits + 4u);
        p->char_gap_ms = (uint32_t)ics_dits * dit;
        p->word_gap_ms = (uint32_t)iws_dits * dit;
    } else if (pace_wpm < listen_wpm) {
        /* Exact ARRL Farnsworth formula:
         * ta_ms = (60000 * c - 37200 * s) / (s * c)
         * char_gap = (3 / 19) * ta_ms, word_gap = (7 / 19) * ta_ms */
        const uint32_t num   = 60000u * (uint32_t)listen_wpm - 37200u * (uint32_t)pace_wpm;
        const uint32_t denom = (uint32_t)pace_wpm * (uint32_t)listen_wpm;
        const uint32_t ta_ms = num / denom;
        p->char_gap_ms = (ta_ms * 3u + 9u) / 19u;
        p->word_gap_ms = (ta_ms * 7u + 9u) / 19u;
        if (p->char_gap_ms < 3u * dit) p->char_gap_ms = 3u * dit;
        if (p->word_gap_ms < 7u * dit) p->word_gap_ms = 7u * dit;
    } else {
        p->char_gap_ms = 3u * dit;
        p->word_gap_ms = 7u * dit;
    }

    if (override_ics_mode == 1u) {
        /* Word Doubler: ON (less ICS) = midpoint between 3 dits and current char_gap */
        p->char_gap_ms = (3u * dit + p->char_gap_ms) / 2u;
    } else if (override_ics_mode == 2u) {
        /* Word Doubler: ON (true WPM) = standard 3-dit char spacing */
        p->char_gap_ms = 3u * dit;
    }
}

static uint16_t active_pitch(const mplay_t *p)
{
    if (p->silent)
        return 0u;
    if (p->alt_pitch)
        return MPLAY_ApplyToneShift(p->base_pitch_hz, p->tone_shift ? p->tone_shift : 1u);
    return p->base_pitch_hz;
}

static void begin_symbol(mplay_t *p, uint32_t now_ms)
{
    while (p->sym_idx < p->len) {
        const uint8_t sym = p->syms[p->sym_idx];
        if (sym == MORSE_TONE_TOGGLE) {
            p->alt_pitch = !p->alt_pitch;
            p->sym_idx++;
            continue;
        }
        if (sym == MORSE_PAUSE) {
            p->sym_idx++;
            p->state        = MPLAY_WORD_GAP;
            p->out_tone_hz  = 0u;
            p->state_end_ms = now_ms + (p->silent ? 10u : (3u * p->word_gap_ms));
            return;
        }
        if (sym == ' ') {
            p->sym_idx++;
            /* 1 dit already elapsed in elem_gap -> add word_gap - dit */
            const uint32_t extra = (p->word_gap_ms > p->elem_gap_ms)
                                 ? (p->word_gap_ms - p->elem_gap_ms) : p->dit_ms;
            p->state        = MPLAY_WORD_GAP;
            p->out_tone_hz  = 0u;
            p->state_end_ms = now_ms + (p->silent ? 2u : extra);
            return;
        }
        const uint8_t code = MORSE_Encode(sym);
        const uint8_t elen = MORSE_CodeLen(code);
        if (elen == 0u) {
            p->sym_idx++;
            continue;
        }
        p->cur_code         = code;
        p->cur_elem_len     = elen;
        p->elem_idx         = 0u;
        p->sym_just_started = true;
        const bool is_dah   = ((code >> (elen - 1u)) & 1u) != 0u;
        p->state            = MPLAY_MARK;
        p->out_tone_hz      = active_pitch(p);
        p->state_end_ms     = now_ms + (p->silent ? 2u : (is_dah ? p->dah_ms : p->dit_ms));
        return;
    }

    p->state         = MPLAY_IDLE;
    p->out_tone_hz   = 0u;
    p->played_ms     = now_ms - p->started_ms;
    p->finished_flag = true;
}

void MPLAY_StartSyms(mplay_t *p, const uint8_t *syms, uint8_t len,
                     bool silent, uint32_t now_ms)
{
    MPLAY_Stop(p);
    if (!syms || len == 0u) {
        p->finished_flag = true;
        return;
    }
    if (len > MPLAY_MAX_SYMS) len = MPLAY_MAX_SYMS;
    memcpy(p->syms, syms, len);
    p->len           = len;
    p->sym_idx       = 0u;
    p->silent        = silent;
    p->alt_pitch     = false;
    p->started_ms    = now_ms;
    p->played_ms     = 0u;
    p->finished_flag = false;
    begin_symbol(p, now_ms);
}

void MPLAY_StartText(mplay_t *p, const char *text, const char *my_call,
                     bool silent, uint32_t now_ms)
{
    uint8_t buf[MPLAY_MAX_SYMS];
    const uint8_t n = MORSE_ParseText(text, my_call, buf, sizeof(buf));
    MPLAY_StartSyms(p, buf, n, silent, now_ms);
}

static void start_chime(mplay_t *p, uint8_t count, const uint16_t *hz,
                        const uint16_t *ms, uint32_t now_ms)
{
    MPLAY_Stop(p);
    p->chime_count = count;
    p->chime_idx   = 0u;
    for (uint8_t i = 0u; i < count && i < 3u; i++) {
        p->chime_hz[i] = hz[i];
        p->chime_ms[i] = ms[i];
    }
    p->state        = MPLAY_CHIME;
    p->out_tone_hz  = p->chime_hz[0];
    p->state_end_ms = now_ms + p->chime_ms[0];
}

void MPLAY_ChimeOk(mplay_t *p, uint32_t now_ms)
{
    static const uint16_t hz[2] = { 440u, 587u };
    static const uint16_t ms[2] = {  90u, 170u };
    start_chime(p, 2u, hz, ms, now_ms);
}

void MPLAY_ChimeErr(mplay_t *p, uint32_t now_ms)
{
    static const uint16_t hz[2] = { 366u, 330u };
    static const uint16_t ms[2] = {  90u, 170u };
    start_chime(p, 2u, hz, ms, now_ms);
}

void MPLAY_ChimeLevelUp(mplay_t *p, uint32_t now_ms)
{
    static const uint16_t hz[3] = { 523u, 659u, 784u };
    static const uint16_t ms[3] = {  90u,  90u, 200u };
    start_chime(p, 3u, hz, ms, now_ms);
}

uint16_t MPLAY_Step(mplay_t *p, uint32_t now_ms)
{
    p->sym_just_started = false;
    p->finished_flag    = false;

    if (p->state == MPLAY_IDLE) {
        p->out_tone_hz = 0u;
        return 0u;
    }

    if ((int32_t)(now_ms - p->state_end_ms) < 0)
        return p->out_tone_hz;

    if (p->state == MPLAY_CHIME) {
        p->chime_idx++;
        if (p->chime_idx >= p->chime_count) {
            p->state         = MPLAY_IDLE;
            p->out_tone_hz   = 0u;
            p->finished_flag = true;
        } else {
            p->out_tone_hz  = p->chime_hz[p->chime_idx];
            p->state_end_ms = now_ms + p->chime_ms[p->chime_idx];
        }
        return p->out_tone_hz;
    }

    if (p->state == MPLAY_MARK) {
        p->out_tone_hz  = 0u;
        p->elem_idx++;
        if (p->elem_idx < p->cur_elem_len) {
            p->state        = MPLAY_ELEM_GAP;
            p->state_end_ms = now_ms + (p->silent ? 1u : p->elem_gap_ms);
        } else {
            /* End of character */
            p->sym_idx++;
            if (p->sym_idx >= p->len) {
                p->state         = MPLAY_IDLE;
                p->played_ms     = now_ms - p->started_ms;
                p->finished_flag = true;
            } else if (p->syms[p->sym_idx] == ' ' || p->syms[p->sym_idx] == MORSE_PAUSE) {
                p->state        = MPLAY_ELEM_GAP;
                p->state_end_ms = now_ms + (p->silent ? 1u : p->elem_gap_ms);
            } else {
                p->state        = MPLAY_CHAR_GAP;
                p->state_end_ms = now_ms + (p->silent ? 1u : p->char_gap_ms);
            }
        }
        return 0u;
    }

    if (p->state == MPLAY_ELEM_GAP) {
        if (p->elem_idx < p->cur_elem_len) {
            const uint8_t shift = (uint8_t)(p->cur_elem_len - 1u - p->elem_idx);
            const bool is_dah   = ((p->cur_code >> shift) & 1u) != 0u;
            p->state        = MPLAY_MARK;
            p->out_tone_hz  = active_pitch(p);
            p->state_end_ms = now_ms + (p->silent ? 2u : (is_dah ? p->dah_ms : p->dit_ms));
            return p->out_tone_hz;
        }
        begin_symbol(p, now_ms);
        return p->out_tone_hz;
    }

    /* MPLAY_CHAR_GAP or MPLAY_WORD_GAP */
    begin_symbol(p, now_ms);
    return p->out_tone_hz;
}
