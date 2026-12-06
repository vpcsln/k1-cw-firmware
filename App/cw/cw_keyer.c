#include "cw/cw_keyer.h"

#include <string.h>

#define CWK_STRAIGHT_MAX_MS 10000u  /* 10 s stuck-key safety cutoff */
#define CWK_CHATTER_US      5000u   /* 5 ms Ultimatic chatter guard */

void CWK_DefaultCfg(cwk_cfg_t *cfg)
{
    memset(cfg, 0, sizeof(*cfg));
    cfg->mode            = CWK_IAMBIC_B;
    cfg->wpm             = 18u;
    cfg->weight_pct      = 50u;
    cfg->curtis_dit_pct  = 75u; /* Morserino-32 Enhanced Curtis B */
    cfg->curtis_dah_pct  = 45u;
    cfg->acs_dits        = 0u;
    cfg->latency_eighths = 4u;  /* 50% of a dit */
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

static void start_elem(cwk_state_t *s, uint8_t elem, uint32_t now_us, uint32_t now_ms)
{
    s->cur_elem         = elem;
    s->phase            = CWK_PH_MARK;
    s->phase_start_us   = now_us;
    s->phase_dur_us     = (elem == 2u) ? s->dah_mark_us : s->dit_mark_us;
    s->key_down         = true;
    s->last_activity_ms = now_ms;
    /* Clear memory of the element now being sent (Ultimatic keeps opposite!). */
    if (s->cfg.mode == CWK_ULTIMATIC)
        s->mem_mask &= (uint8_t)~elem;
    else
        s->mem_mask = 0u;
}

bool CWK_Step(cwk_state_t *s, bool left, bool right, bool ptt,
              uint32_t now_us, uint32_t now_ms, cwk_event_t *ev_out)
{
    if (ev_out) {
        ev_out->type    = CWK_EV_NONE;
        ev_out->at_ms   = now_ms;
        ev_out->mark_ms = 0u;
    }

    bool dit = s->cfg.swap ? right : left;
    bool dah = s->cfg.swap ? left  : right;

    /* Non-Squeeze single-lever filter: mask second lever while first is held. */
    if (s->cfg.mode == CWK_NONSQUEEZE) {
        if (dit && dah) {
            if (s->nonsq_hold == 1u)      dah = false;
            else if (s->nonsq_hold == 2u) dit = false;
            else                          dah = false; /* simultaneous -> dit */
        } else if (dit) {
            s->nonsq_hold = 1u;
        } else if (dah) {
            s->nonsq_hold = 2u;
        } else {
            s->nonsq_hold = 0u;
        }
    }

    const uint8_t raw = (uint8_t)((dit ? 1u : 0u) | (dah ? 2u : 0u));
    const uint8_t rising  = (uint8_t)(raw & (uint8_t)~s->prev_raw);
    const uint8_t falling = (uint8_t)(s->prev_raw & (uint8_t)~raw);

    /* Track Ultimatic rising edges & 5 ms opening chatter guard. */
    if (falling & 1u) s->chatter_until_us[0] = now_us + CWK_CHATTER_US;
    if (falling & 2u) s->chatter_until_us[1] = now_us + CWK_CHATTER_US;

    bool dit_rise = (rising & 1u) != 0u;
    bool dah_rise = (rising & 2u) != 0u;
    if (s->cfg.mode == CWK_ULTIMATIC) {
        if (dit_rise && (int32_t)(now_us - s->chatter_until_us[0]) < 0)
            dit_rise = false;
        if (dah_rise && (int32_t)(now_us - s->chatter_until_us[1]) < 0)
            dah_rise = false;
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
        if (!s->straight_cutoff && (dit || dah)) {
            uint8_t first = 0u;
            if (dit && dah)
                first = (s->cfg.mode == CWK_ULTIMATIC && s->last_closed == 2u) ? 2u : 1u;
            else
                first = dit ? 1u : 2u;
            s->first_elem = first;
            start_elem(s, first, now_us, now_ms);
            return true;
        }
        s->key_down = false;
        return false;
    }

    if (s->phase == CWK_PH_MARK) {
        s->last_activity_ms = now_ms;
        const uint32_t elapsed = now_us - s->phase_start_us;

        /* Paddle memory latching during mark */
        if (s->cfg.mode == CWK_IAMBIC_B) {
            const uint32_t thr = (s->cur_elem == 2u) ? s->curtis_dah_us : s->curtis_dit_us;
            if (elapsed >= thr) {
                if (s->cur_elem == 1u && dah) s->mem_mask |= 2u;
                if (s->cur_elem == 2u && dit) s->mem_mask |= 1u;
            }
        } else if (s->cfg.mode == CWK_ULTIMATIC) {
            if (s->cur_elem == 1u && dah_rise) s->mem_mask |= 2u;
            if (s->cur_elem == 2u && dit_rise) s->mem_mask |= 1u;
        }

        if (elapsed >= s->phase_dur_us) {
            const uint32_t mark_dur_us = s->phase_dur_us;
            s->key_down       = false;
            s->phase          = CWK_PH_GAP;
            s->phase_start_us = now_us;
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
        const uint32_t elapsed = now_us - s->phase_start_us;
        const uint8_t  opp = (s->cur_elem == 1u) ? 2u : 1u;

        /* Latch opposite paddle throughout gap; same paddle only after latency window */
        if (s->cfg.mode == CWK_IAMBIC_A || s->cfg.mode == CWK_IAMBIC_B) {
            if (opp == 2u && dah) s->mem_mask |= 2u;
            if (opp == 1u && dit) s->mem_mask |= 1u;
            if (elapsed >= s->latency_us) {
                if (s->cur_elem == 1u && dit_rise) s->mem_mask |= 1u;
                if (s->cur_elem == 2u && dah_rise) s->mem_mask |= 2u;
            }
        } else if (s->cfg.mode == CWK_ULTIMATIC) {
            if (opp == 2u && dah_rise) s->mem_mask |= 2u;
            if (opp == 1u && dit_rise) s->mem_mask |= 1u;
        }

        if (elapsed >= s->phase_dur_us) {
            uint8_t next = 0u;
            const bool allow_same = (elapsed >= s->latency_us);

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
                if (dit && dah)
                    next = opp;
                else if (s->mem_mask & opp)
                    next = opp;
                else if (dit && (s->cur_elem != 1u || allow_same))
                    next = 1u;
                else if (dah && (s->cur_elem != 2u || allow_same))
                    next = 2u;
            } else { /* CWK_IAMBIC_B */
                if (dit && dah)
                    next = opp;
                else if (s->mem_mask & opp)
                    next = opp;
                else if (s->mem_mask & s->cur_elem)
                    next = s->cur_elem;
                else if (dit && (s->cur_elem != 1u || allow_same))
                    next = 1u;
                else if (dah && (s->cur_elem != 2u || allow_same))
                    next = 2u;
            }

            if (next != 0u) {
                start_elem(s, next, now_us, now_ms);
                return true;
            }
            /* End of character: enter Auto Character Space if configured */
            if (s->acs_extra_us > 0u) {
                s->phase          = CWK_PH_ACS;
                s->phase_start_us = now_us;
                s->phase_dur_us   = s->acs_extra_us;
                s->mem_mask       = 0u;
            } else {
                s->phase    = CWK_PH_IDLE;
                s->cur_elem = 0u;
                s->mem_mask = 0u;
            }
        }
        return false;
    }

    /* CWK_PH_ACS: enforce minimum inter-character gap while buffering early presses */
    s->last_activity_ms = now_ms;
    if (dit) s->mem_mask |= 1u;
    if (dah) s->mem_mask |= 2u;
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
            start_elem(s, next, now_us, now_ms);
            return true;
        }
        s->phase    = CWK_PH_IDLE;
        s->cur_elem = 0u;
    }
    return false;
}
