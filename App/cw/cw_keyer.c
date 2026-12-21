#include "cw/cw_keyer.h"

#include <string.h>

#define CWK_STRAIGHT_MAX_MS 10000u  /* 10 s stuck-key safety cutoff */
#define CWK_CHATTER_US      10000u  /* 10 ms per-lever opening chatter guard */

/* Crisp asymmetric Kenneth Kuhn integrator:
 *  - 3 ms press qualification: rejects 1-2 ms EMI, contact bounce & REG_64
 *    glitches while feeling instantaneous at 5..60 WPM.
 *  - 4 ms release hysteresis: cleanly suppresses contact bounce without
 *    dragging paddle release past the Curtis B squeeze window. */
#define CWK_DEB_PRESS       3u
#define CWK_DEB_MAX         4u

void CWK_DefaultCfg(cwk_cfg_t *cfg)
{
    memset(cfg, 0, sizeof(*cfg));
    cfg->mode            = CWK_IAMBIC_B;
    cfg->wpm             = 18u;
    cfg->weight_pct      = 50u;
    cfg->curtis_dit_pct  = 40u; /* Enhanced Curtis B sweet spot (K1EL / M32) */
    cfg->curtis_dah_pct  = 40u;
    cfg->acs_dits        = 0u;
    cfg->latency_eighths = 2u;  /* Crisp 25% repeat latency */
    cfg->swap            = false;
}

static void recompute_timing(cwk_state_t *s)
{
    uint8_t wpm = s->cfg.wpm;
    if (wpm < 5u)  wpm = 5u;
    if (wpm > 60u) wpm = 60u;

    uint8_t wt = s->cfg.weight_pct;
    if (wt < 35u) wt = 35u;
    if (wt > 65u) wt = 65u;

    uint8_t cdit = (s->cfg.curtis_dit_pct <= 100u) ? s->cfg.curtis_dit_pct : 100u;
    uint8_t cdah = (s->cfg.curtis_dah_pct <= 100u) ? s->cfg.curtis_dah_pct : 100u;
    uint8_t lat  = (s->cfg.latency_eighths <= 8u)  ? s->cfg.latency_eighths : 8u;

    const uint32_t u = 1200000u / (uint32_t)wpm;
    const int32_t  delta = ((int32_t)u * ((int32_t)wt - 50)) / 50;

    s->dit_us        = u;
    s->dit_mark_us   = (uint32_t)((int32_t)u + delta);
    s->dah_mark_us   = (uint32_t)((int32_t)(3u * u) + delta);
    s->elem_gap_us   = (uint32_t)((int32_t)u - delta);
    s->curtis_dit_us = (s->dit_mark_us * (uint32_t)cdit) / 100u;
    s->curtis_dah_us = (s->dah_mark_us * (uint32_t)cdah) / 100u;
    s->latency_us    = (u * (uint32_t)lat) / 8u;
    if (s->latency_us > s->elem_gap_us)
        s->latency_us = s->elem_gap_us;

    if (s->cfg.acs_dits >= 2u && s->cfg.acs_dits <= 4u)
        s->acs_extra_us = (uint32_t)(s->cfg.acs_dits - 1u) * u;
    else
        s->acs_extra_us = 0u;
}

void CWK_Init(cwk_state_t *s, const cwk_cfg_t *cfg)
{
    memset(s, 0, sizeof(*s));
    if (cfg)
        s->cfg = *cfg;
    else
        CWK_DefaultCfg(&s->cfg);
    recompute_timing(s);
}

void CWK_ApplyCfg(cwk_state_t *s, const cwk_cfg_t *cfg)
{
    if (!cfg)
        return;
    s->cfg = *cfg;
    recompute_timing(s);
}

void CWK_Reset(cwk_state_t *s)
{
    const cwk_cfg_t saved = s->cfg;
    CWK_Init(s, &saved);
}

static void start_elem(cwk_state_t *s, uint8_t elem, uint8_t raw,
                       uint32_t start_us, uint32_t now_ms)
{
    const uint8_t opp = (elem == 1u) ? 2u : 1u;
    s->cur_elem         = elem;
    s->phase            = CWK_PH_MARK;
    s->phase_start_us   = start_us;
    s->phase_dur_us     = (elem == 2u) ? s->dah_mark_us : s->dit_mark_us;
    s->key_down         = true;
    s->mark_squeeze     = ((raw & 3u) == 3u);
    s->opp_held_start   = ((raw & opp) != 0u);
    s->last_activity_ms = now_ms;
    /* Clear memory of the element now being sent (Ultimatic keeps opposite).
     * In Classic Curtis B (thr == 0), a simultaneous squeeze at element start
     * immediately latches the opposite paddle (true 8044B hardware behavior). */
    if (s->cfg.mode == CWK_ULTIMATIC) {
        s->mem_mask &= (uint8_t)~elem;
    } else {
        s->mem_mask = 0u;
        if (s->cfg.mode == CWK_IAMBIC_B && (raw & opp) != 0u) {
            const uint32_t thr = (elem == 2u) ? s->curtis_dah_us : s->curtis_dit_us;
            if (thr == 0u)
                s->mem_mask |= opp;
        }
    }
}

/* Phase-locked transition timestamp: keeps intra-character rhythm drift-free
 * across occasional 1-2 ms LCD line blits while resyncing if stalled. */
static inline uint32_t locked_next_start(const cwk_state_t *s, uint32_t now_us)
{
    const uint32_t ideal = s->phase_start_us + s->phase_dur_us;
    const uint32_t late  = now_us - ideal;
    return (late < (s->dit_us >> 1)) ? ideal : now_us;
}

/* ---- Per-Contact Asymmetric Integrator Debouncer ------------------------ */
void CWK_DebInit(cwk_deb_t *d, uint8_t initial_raw, uint32_t now_us)
{
    memset(d, 0, sizeof(*d));
    d->stable  = (uint8_t)(initial_raw & 0x07u);
    d->closed  = d->stable; /* preserve brief initial tap across TX warm-up */
    d->last_us = now_us;
    for (uint8_t i = 0u; i < 3u; i++) {
        if ((d->stable >> i) & 1u)
            d->cnt[i] = CWK_DEB_MAX;
    }
}

uint8_t CWK_DebTick(cwk_deb_t *d, uint8_t raw, uint32_t now_us)
{
    const int32_t diff_us = (int32_t)(now_us - d->last_us);
    if (diff_us < 1000)
        return d->stable;
    const uint32_t dt_us = (uint32_t)diff_us;
    d->last_us = now_us;

    /* Scale release decay if a brief loop stall occurred, while keeping at least
     * one extra confirmation sample so a single-poll open glitch after a stall
     * cannot falsely drop a held lever. Press qualification always steps by 1. */
    uint32_t dec = dt_us / 1000u;
    if (dec < 1u)
        dec = 1u;
    if (dec > (CWK_DEB_MAX - 1u))
        dec = (CWK_DEB_MAX - 1u);

    uint8_t rose = 0u;
    for (uint8_t i = 0u; i < 3u; i++) {
        const uint8_t bit = (uint8_t)(1u << i);
        if (raw & bit) {
            if (d->cnt[i] < CWK_DEB_MAX)
                d->cnt[i]++;
            if (!(d->stable & bit) && d->cnt[i] >= CWK_DEB_PRESS) {
                d->stable |= bit;
                d->cnt[i]  = CWK_DEB_MAX; /* snap to full hysteresis once latched */
                d->closed |= bit;
                rose      |= bit;
            }
        } else {
            if (d->cnt[i] > (uint8_t)dec)
                d->cnt[i] = (uint8_t)(d->cnt[i] - (uint8_t)dec);
            else
                d->cnt[i] = 0u;
            if ((d->stable & bit) && d->cnt[i] == 0u)
                d->stable &= (uint8_t)~bit;
        }
    }
    /* Same-ms squeeze: DAH counts as later so squeeze from rest begins with DIT */
    if (rose & 0x02u)      d->last_closed = 2u;
    else if (rose & 0x01u) d->last_closed = 1u;
    return d->stable;
}

uint8_t CWK_DebConsumeClosed(cwk_deb_t *d)
{
    const uint8_t c = d->closed;
    d->closed = 0u;
    return c;
}

bool CWK_StepEx(cwk_state_t *s, bool left, bool right, bool ptt,
                uint8_t closed_raw, uint32_t now_us, uint32_t now_ms, cwk_event_t *ev_out)
{
    if (ev_out) {
        ev_out->type    = CWK_EV_NONE;
        ev_out->at_ms   = now_ms;
        ev_out->mark_ms = 0u;
    }

    bool dit = s->cfg.swap ? right : left;
    bool dah = s->cfg.swap ? left  : right;
    bool dit_closed = s->cfg.swap ? ((closed_raw & 0x02u) != 0u) : ((closed_raw & 0x01u) != 0u);
    bool dah_closed = s->cfg.swap ? ((closed_raw & 0x01u) != 0u) : ((closed_raw & 0x02u) != 0u);

    /* Non-Squeeze single-lever filter: mask second lever while first is held. */
    if (s->cfg.mode == CWK_NONSQUEEZE) {
        if (dit && dah) {
            if (s->nonsq_hold == 1u)      { dah = false; dah_closed = false; }
            else if (s->nonsq_hold == 2u) { dit = false; dit_closed = false; }
            else                          { dah = false; dah_closed = false; }
        } else if (dit) {
            s->nonsq_hold = 1u;
        } else if (dah) {
            s->nonsq_hold = 2u;
        } else {
            s->nonsq_hold = 0u;
        }
    }

    const uint8_t raw_in  = (uint8_t)((dit ? 1u : 0u) | (dah ? 2u : 0u));
    const uint8_t falling = (uint8_t)(s->prev_raw & (uint8_t)~raw_in);

    /* Per-lever 10 ms opening chatter guard (all modes & all phases, wraparound-safe).
     * Suppresses transient opening recoil across IDLE/MARK/GAP/ACS; if the lever
     * is genuinely held past 10 ms, prev_raw stayed 0 so a clean rise fires on expiry. */
    if (falling & 1u) { s->chatter_until_us[0] = now_us + CWK_CHATTER_US; s->chatter_active[0] = true; }
    if (falling & 2u) { s->chatter_until_us[1] = now_us + CWK_CHATTER_US; s->chatter_active[1] = true; }

    if (s->chatter_active[0]) {
        if ((int32_t)(now_us - s->chatter_until_us[0]) >= 0) {
            s->chatter_active[0] = false;
        } else {
            dit        = false;
            dit_closed = false;
        }
    }
    if (s->chatter_active[1]) {
        if ((int32_t)(now_us - s->chatter_until_us[1]) >= 0) {
            s->chatter_active[1] = false;
        } else {
            dah        = false;
            dah_closed = false;
        }
    }

    const uint8_t raw    = (uint8_t)((dit ? 1u : 0u) | (dah ? 2u : 0u));
    const uint8_t rising = (uint8_t)((raw & (uint8_t)~s->prev_raw) |
                                     (dit_closed ? 1u : 0u) | (dah_closed ? 2u : 0u));
    const bool dit_rise  = (rising & 1u) != 0u;
    const bool dah_rise  = (rising & 2u) != 0u;

    /* Track first-engaged lever for simultaneous start / ACS */
    if (raw == 1u || raw == 2u) {
        s->first_elem = raw;
    } else if (raw == 3u) {
        if (s->prev_raw == 1u || s->prev_raw == 2u) s->first_elem = s->prev_raw;
        else if (s->prev_raw == 0u)                 s->first_elem = 1u;
    }

    if (dit_rise) s->last_closed = 1u;
    if (dah_rise) s->last_closed = 2u;
    s->prev_raw = raw;

    /* Straight key input: PTT is always straight; STRAIGHT mode treats any paddle as straight. */
    const bool straight_held = ptt || (s->cfg.mode == CWK_STRAIGHT && raw != 0u);
    if (!straight_held)
        s->straight_cutoff = false;

    if (s->phase == CWK_PH_STRAIGHT) {
        s->last_activity_ms = now_ms;
        if ((now_ms - s->straight_start_ms) >= CWK_STRAIGHT_MAX_MS)
            s->straight_cutoff = true;
        if (!straight_held || s->straight_cutoff) {
            s->key_down = false;
            s->phase    = CWK_PH_IDLE;
            if (ev_out) {
                ev_out->type    = CWK_EV_STRAIGHT_UP;
                ev_out->at_ms   = now_ms;
                ev_out->mark_ms = (uint16_t)(now_ms - s->straight_start_ms);
            }
        }
        return s->key_down;
    }

    if (s->phase == CWK_PH_IDLE) {
        if (straight_held && !s->straight_cutoff) {
            s->phase             = CWK_PH_STRAIGHT;
            s->key_down          = true;
            s->straight_start_ms = now_ms;
            s->last_activity_ms  = now_ms;
            if (ev_out) {
                ev_out->type  = CWK_EV_STRAIGHT_DOWN;
                ev_out->at_ms = now_ms;
            }
            return true;
        }
        if (!s->straight_cutoff && (dit || dah || dit_closed || dah_closed)) {
            uint8_t first = 0u;
            const bool want_dit = dit || dit_closed;
            const bool want_dah = dah || dah_closed;
            if (want_dit && want_dah)
                first = (s->cfg.mode == CWK_ULTIMATIC && s->last_closed == 2u) ? 2u
                      : (s->first_elem == 2u ? 2u : 1u);
            else
                first = want_dit ? 1u : 2u;
            s->first_elem = first;
            start_elem(s, first, raw, now_us, now_ms);
            return true;
        }
        s->key_down = false;
        return false;
    }

    if (s->phase == CWK_PH_MARK) {
        s->last_activity_ms = now_ms;
        const uint32_t elapsed = now_us - s->phase_start_us;
        const uint8_t  opp     = (s->cur_elem == 1u) ? 2u : 1u;
        const bool     opp_now = (opp == 1u) ? (dit || dit_closed) : (dah || dah_closed);
        const bool     opp_rise  = (opp == 1u) ? dit_rise : dah_rise;
        const bool     same_rise = (s->cur_elem == 1u) ? dit_rise : dah_rise;

        if (dit && dah)
            s->mark_squeeze = true;

        /* Paddle memory latching during mark:
         * - Enhanced Curtis B (Iambic B):
         *     1) Fresh intentional opposite-paddle tap (not squeezing!) ALWAYS
         *        latches dot/dash memory so fast alternating letters (A,N,R,K,W)
         *        never drop elements at any WPM.
         *     2) Squeeze holding (both paddles held or opposite already held from
         *        previous element) latches once elapsed >= Curtis Dit%/Dah%
         *        threshold — preventing accidental "Mode B bite" on early squeeze
         *        release while behaving identically to classic 8044B at 0%/0%!
         *     3) Fresh same-paddle re-tap in the second half of the mark latches
         *        same-element memory so fast double-taps (I,S,M,H) never drop.
         * - Curtis A (Iambic A):
         *     Single opposite-paddle tap (without squeeze) latches dot/dash memory;
         *     releasing a simultaneous squeeze stops cleanly after current element. */
        if (s->cfg.mode == CWK_IAMBIC_B) {
            const uint32_t thr = (s->cur_elem == 2u) ? s->curtis_dah_us : s->curtis_dit_us;
            if (opp_rise && !s->opp_held_start) {
                s->mem_mask |= opp;
            } else if (opp_now && elapsed >= thr) {
                s->mem_mask |= opp;
            }
            if (same_rise && elapsed >= (s->phase_dur_us >> 1))
                s->mem_mask |= s->cur_elem;
        } else if (s->cfg.mode == CWK_IAMBIC_A) {
            if (opp_rise && !s->mark_squeeze && !(dit && dah))
                s->mem_mask |= opp;
        } else if (s->cfg.mode == CWK_ULTIMATIC) {
            if (opp_rise)
                s->mem_mask |= opp;
        }

        if (elapsed >= s->phase_dur_us) {
            const uint32_t mark_dur_us = s->phase_dur_us;
            s->key_down       = false;
            s->phase          = CWK_PH_GAP;
            s->phase_start_us = locked_next_start(s, now_us);
            s->phase_dur_us   = s->elem_gap_us;
            if (ev_out) {
                ev_out->type    = (s->cur_elem == 2u) ? CWK_EV_DAH : CWK_EV_DIT;
                ev_out->at_ms   = now_ms;
                ev_out->mark_ms = (uint16_t)(mark_dur_us / 1000u);
            }
        }
        return s->key_down;
    }

    if (s->phase == CWK_PH_GAP) {
        s->last_activity_ms = now_ms;
        const uint32_t elapsed   = now_us - s->phase_start_us;
        const uint8_t  opp       = (s->cur_elem == 1u) ? 2u : 1u;
        const bool     same_rise = (s->cur_elem == 1u) ? dit_rise : dah_rise;
        const bool     opp_rise  = (opp == 1u) ? dit_rise : dah_rise;
        const bool     opp_now   = (opp == 1u) ? (dit || dit_closed) : (dah || dah_closed);

        /* Enforce Morserino-style paddle latency blanking during early gap:
         * - Fresh opposite-paddle taps (opp_rise) always latch immediately;
         * - Held opposite paddle (e.g. lingering squeeze release or REG_64 tail)
         *   and same-paddle re-taps latch only after latency_us. */
        if (s->cfg.mode == CWK_IAMBIC_A || s->cfg.mode == CWK_IAMBIC_B) {
            if (opp_rise) {
                s->mem_mask |= opp;
                if (s->cfg.mode == CWK_IAMBIC_A)
                    s->mark_squeeze = false;
            } else if (opp_now && elapsed >= s->latency_us) {
                s->mem_mask |= opp;
            }
            if (same_rise && elapsed >= s->latency_us)
                s->mem_mask |= s->cur_elem;
        } else if (s->cfg.mode == CWK_ULTIMATIC) {
            if (opp == 2u && dah_rise) s->mem_mask |= 2u;
            if (opp == 1u && dit_rise) s->mem_mask |= 1u;
        }

        if (elapsed >= s->phase_dur_us) {
            uint8_t next = 0u;

            if (s->cfg.mode == CWK_ULTIMATIC) {
                if ((s->mem_mask & 3u) == 3u)
                    next = (s->last_closed == 2u) ? 2u : 1u;
                else if (s->mem_mask & 1u)
                    next = 1u;
                else if (s->mem_mask & 2u)
                    next = 2u;
                else if (dit && dah)
                    next = (s->last_closed == 2u) ? 2u : 1u;
                else if (dit)
                    next = 1u;
                else if (dah)
                    next = 2u;
            } else if (s->cfg.mode == CWK_NONSQUEEZE) {
                if (dit)      next = 1u;
                else if (dah) next = 2u;
            } else if (s->cfg.mode == CWK_IAMBIC_A) {
                /* Curtis A: if squeezed during mark and both released -> stop;
                 * otherwise honor active paddles and single-tap opposite memory. */
                if (dit && dah)
                    next = opp;
                else if (dit)
                    next = 1u;
                else if (dah)
                    next = 2u;
                else if (!s->mark_squeeze && (s->mem_mask & opp))
                    next = opp;
                else if (s->mem_mask & s->cur_elem)
                    next = s->cur_elem;
            } else { /* CWK_IAMBIC_B */
                if (dit && dah)
                    next = opp;
                else if (s->mem_mask & opp)
                    next = opp;
                else if (s->mem_mask & s->cur_elem)
                    next = s->cur_elem;
                else if (dit)
                    next = 1u;
                else if (dah)
                    next = 2u;
            }

            if (next != 0u) {
                start_elem(s, next, raw, locked_next_start(s, now_us), now_ms);
                return true;
            }
            /* End of character: enter Auto Character Space if configured */
            if (s->acs_extra_us > 0u) {
                s->phase          = CWK_PH_ACS;
                s->phase_start_us = locked_next_start(s, now_us);
                s->phase_dur_us   = s->acs_extra_us;
                s->mem_mask       = 0u;
            } else {
                s->phase          = CWK_PH_IDLE;
                s->cur_elem       = 0u;
                s->mem_mask       = 0u;
                s->mark_squeeze   = false;
                s->opp_held_start = false;
            }
        }
        return false;
    }

    /* CWK_PH_ACS: enforce minimum inter-character gap while buffering early presses */
    s->last_activity_ms = now_ms;
    if (dit || dit_closed) s->mem_mask |= 1u;
    if (dah || dah_closed) s->mem_mask |= 2u;
    if ((now_us - s->phase_start_us) >= s->phase_dur_us) {
        uint8_t next = 0u;
        if ((s->mem_mask & 1u) && (s->mem_mask & 2u))
            next = (s->cfg.mode == CWK_ULTIMATIC && s->last_closed == 2u) ? 2u : 1u;
        else if (s->mem_mask & 1u)
            next = 1u;
        else if (s->mem_mask & 2u)
            next = 2u;
        else if (dit)
            next = 1u;
        else if (dah)
            next = 2u;

        s->mem_mask = 0u;
        if (next != 0u) {
            start_elem(s, next, raw, locked_next_start(s, now_us), now_ms);
            return true;
        }
        s->phase          = CWK_PH_IDLE;
        s->cur_elem       = 0u;
        s->mark_squeeze   = false;
        s->opp_held_start = false;
    }
    return false;
}
