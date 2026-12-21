#ifndef CW_KEYER_H
#define CW_KEYER_H

#include <stdbool.h>
#include <stdint.h>

/* All 5 Morserino-32 / Alt2 keyer modes */
typedef enum {
    CWK_STRAIGHT  = 0,
    CWK_IAMBIC_A  = 1,
    CWK_IAMBIC_B  = 2,
    CWK_ULTIMATIC = 3,
    CWK_NONSQUEEZE = 4,
    CWK_MODE_COUNT = 5
} cwk_mode_t;

typedef struct {
    uint8_t mode;            /* cwk_mode_t (default CWK_IAMBIC_B) */
    uint8_t wpm;             /* 5..60 (default 18) */
    uint8_t weight_pct;      /* 35..65% (default 50) */
    uint8_t curtis_dit_pct;  /* 0..100% (default 75 = Morserino B) */
    uint8_t curtis_dah_pct;  /* 0..100% (default 45 = Morserino B) */
    uint8_t acs_dits;        /* 0=Off, 2, 3, 4 (default 0) */
    uint8_t latency_eighths; /* 0..8 eighths of a dit (default 4 = 50%) */
    bool    swap;            /* swap dit/dah paddles */
} cwk_cfg_t;

typedef enum {
    CWK_EV_NONE = 0,
    CWK_EV_DIT,              /* automatic dit finished */
    CWK_EV_DAH,              /* automatic dah finished */
    CWK_EV_STRAIGHT_DOWN,    /* straight key closed */
    CWK_EV_STRAIGHT_UP       /* straight key released */
} cwk_ev_type_t;

typedef struct {
    cwk_ev_type_t type;
    uint32_t      at_ms;
    uint16_t      mark_ms;   /* for STRAIGHT_UP or element duration */
} cwk_event_t;

typedef enum {
    CWK_PH_IDLE = 0,
    CWK_PH_MARK,
    CWK_PH_GAP,
    CWK_PH_ACS,
    CWK_PH_STRAIGHT
} cwk_phase_t;

typedef struct {
    cwk_cfg_t   cfg;
    cwk_phase_t phase;
    bool        key_down;
    bool        mark_squeeze;    /* both paddles squeezed during current mark */
    bool        opp_held_start;  /* opposite paddle was already held at mark start */
    uint8_t     cur_elem;        /* 1=dit, 2=dah */
    uint8_t     mem_mask;        /* bit0=dit, bit1=dah */
    uint8_t     prev_raw;        /* previous logical dit(1)|dah(2) */
    uint8_t     last_closed;     /* 1=dit, 2=dah (for Ultimatic) */
    uint8_t     first_elem;      /* for Non-Squeeze */
    uint8_t     nonsq_hold;      /* latched lever in Non-Squeeze */
    uint32_t    phase_start_us;
    uint32_t    phase_dur_us;
    uint32_t    dit_us;
    uint32_t    dit_mark_us;
    uint32_t    dah_mark_us;
    uint32_t    elem_gap_us;
    uint32_t    curtis_dit_us;
    uint32_t    curtis_dah_us;
    uint32_t    latency_us;
    uint32_t    acs_extra_us;
    uint32_t    chatter_until_us[2]; /* 10 ms per-lever opening chatter guard */
    bool        chatter_active[2];   /* wraparound-safe active flags */
    uint32_t    straight_start_ms;
    bool        straight_cutoff;
    uint32_t    last_activity_ms;
} cwk_state_t;

/* Per-contact independent asymmetric paddle/PTT integrator debouncer
 * (Kenneth Kuhn integrator: crisp 3 ms press, 4 ms release hysteresis,
 *  dt-aware stall recovery, plus latched closure capture). */
typedef struct {
    uint8_t  cnt[3];         /* 0..4 per bit: 0=LEFT, 1=RIGHT, 2=PTT */
    uint8_t  stable;         /* current debounced bitmask */
    uint8_t  closed;         /* latched rising edges since last consume */
    uint8_t  last_closed;    /* 1=LEFT, 2=RIGHT (for simultaneous squeeze order) */
    uint32_t last_us;
} cwk_deb_t;

void    CWK_DebInit(cwk_deb_t *d, uint8_t initial_raw, uint32_t now_us);
uint8_t CWK_DebTick(cwk_deb_t *d, uint8_t raw, uint32_t now_us);
uint8_t CWK_DebConsumeClosed(cwk_deb_t *d);

/* Default keyer configuration (Morserino-32 Enhanced Curtis B: 75%/45%). */
void CWK_DefaultCfg(cwk_cfg_t *cfg);

/* Initialize / reconfigure keyer timing. */
void CWK_Init(cwk_state_t *s, const cwk_cfg_t *cfg);
void CWK_ApplyCfg(cwk_state_t *s, const cwk_cfg_t *cfg);
void CWK_Reset(cwk_state_t *s);

/* Step the keyer state machine.
 *   left/right : raw debounced physical paddle states (before swap)
 *   ptt        : physical straight-key / PTT input (always straight key)
 *   now_us     : monotonic microsecond clock
 *   now_ms     : monotonic millisecond clock
 *   ev_out     : optional event filled when an element completes or straight edge occurs
 * Returns true when carrier/sidetone should be keyed DOWN. */
bool CWK_StepEx(cwk_state_t *s, bool left, bool right, bool ptt,
                uint8_t closed_raw, uint32_t now_us, uint32_t now_ms, cwk_event_t *ev_out);

static inline bool CWK_Step(cwk_state_t *s, bool left, bool right, bool ptt,
                            uint32_t now_us, uint32_t now_ms, cwk_event_t *ev_out)
{
    return CWK_StepEx(s, left, right, ptt, 0u, now_us, now_ms, ev_out);
}

static inline bool CWK_IsIdle(const cwk_state_t *s)
{
    return s->phase == CWK_PH_IDLE && !s->key_down;
}

static inline uint16_t CWK_DitMs(uint8_t wpm)
{
    if (wpm < 5u)  wpm = 5u;
    if (wpm > 60u) wpm = 60u;
    return (uint16_t)(1200u / wpm);
}

#endif
