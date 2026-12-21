#include "trainer/morse_trainer.h"
#include "trainer/cw_corpora.h"
#include "external/printf/printf.h"

#include <string.h>

#define MT_WIN_MAX          50u
#define MT_NEWEST_WIN_MAX   20u
#define MT_LEARN_STREAK     3u
#define MT_SK_NOISE_MS      10u

/* Today session */
#define TD_REVIEW_MAX       12u
#define TD_REVIEW_MS        90000u
#define TD_MIX_PROMPTS      6u
#define TD_LESSON_MS        210000u
#define TD_LESSON_MIN_MS    45000u      /* left for a character unlocked mid-session */
#define TD_WORDS_MS         120000u
#define TD_TEST_MS          60000u
#define TD_COUNT_PROMPTS    10u         /* answers that make it count as a session */
#define MT_RT_TARGET_MS     600u
#define MT_AWAY_TIMEOUTS    2u          /* unanswered prompts in a row -> pause */
#define MT_PACE_WIN         12u

/* Guided Course VM step indices */
enum {
    GS_PADDLE = 0,
    GS_EXPLORE,
    GS_INTRO,       /* :LESSON */
    GS_LISTEN,
    GS_DRILL,
    GS_ECHO_WARM,
    GS_WORDS_WARM,
    GS_MASTER_CHAR,
    GS_STAGE_GRP3,  /* :STAGES */
    GS_STAGE_WORDS,
    GS_STAGE_ABBR,
    GS_STAGE_CALLS,
    GS_STAGE_SPEED,
    GS_STAGE_MIXED
};

mtrain_t gTrainer;

/* QSO phrases for the Today word block; only those made of known characters are used */
static const char kPhrases[][13] = {
    "CQ CQ DE",     "UR RST 599", "UR RST 579",   "UR 5NN 5NN", "NAME IS",
    "MY QTH IS",    "TNX FER CALL", "TNX FER QSO", "HW CPY",    "GM OM",
    "GA OM",        "GE OM",      "GA DR OM",     "FB OM",      "RIG IS",
    "ANT IS",       "ANT DIPOLE", "WX SUNNY",     "WX RAIN",    "PSE K",
    "PSE AGN",      "PSE RST",    "SRI QRM",      "QSL VIA",    "CUL OM",
    "BEST 73",      "73 ES GL",   "ES 73",        "R R UR",     "R UR RST",
};

uint8_t MT_Popcount64(uint64_t x)
{
    uint8_t c = 0u;
    while (x) {
        x &= (x - 1ULL);
        c++;
    }
    return c;
}

uint8_t MT_GetWindowPct(void)
{
    if (gCwProg.win_n == 0u) return 0u;
    const uint64_t mask = (gCwProg.win_n >= 64u) ? ~0ULL : ((1ULL << gCwProg.win_n) - 1ULL);
    const uint8_t r = MT_Popcount64(gCwProg.win & mask);
    return (uint8_t)((r * 100u + gCwProg.win_n / 2u) / gCwProg.win_n);
}

uint8_t MT_GetNewestPct(void)
{
    if (gCwProg.newest_n == 0u) return 0u;
    const uint32_t mask = (gCwProg.newest_n >= 32u) ? ~0u : ((1u << gCwProg.newest_n) - 1u);
    const uint8_t r = MT_Popcount64(gCwProg.newest_win & mask);
    return (uint8_t)((r * 100u + gCwProg.newest_n / 2u) / gCwProg.newest_n);
}

/* Whole-window rule only; MT_IsPassing() also wants every character to hold up. */
static bool window_passing(bool check_newest)
{
    if (gCwProg.win_n < MT_WIN_MAX)
        return false;
    const uint64_t wmask = (1ULL << MT_WIN_MAX) - 1ULL;
    if (MT_Popcount64(gCwProg.win & wmask) * 10u < MT_WIN_MAX * 9u)
        return false;
    if (check_newest) {
        if (gCwProg.newest_n < 10u)
            return false;
        const uint32_t nmask = (gCwProg.newest_n >= 32u) ? ~0u : ((1u << gCwProg.newest_n) - 1u);
        if (MT_Popcount64(gCwProg.newest_win & nmask) * 10u < (uint32_t)gCwProg.newest_n * 9u)
            return false;
    }
    return true;
}

bool MT_IsPassing(bool check_newest)
{
    return window_passing(check_newest) && MT_GetBlockingSym() == 0u;
}

int8_t MT_GetWeakestSymIdx(const uint8_t *course_syms, uint8_t lesson)
{
    int8_t  best_idx = -1;
    uint8_t best_pct = 101u;
    for (uint8_t i = 0u; i < lesson && i < MORSE_SYMBOLS; i++) {
        const int8_t si = MORSE_Index(course_syms[i]);
        if (si < 0 || gCwProg.tries[si] < 5u)
            continue;
        const uint8_t pct = (uint8_t)((gCwProg.right[si] * 100u) / gCwProg.tries[si]);
        if (pct < best_pct) {
            best_pct = pct;
            best_idx = si;
        }
    }
    return best_idx;
}

/* A character known to be weak: at least 3 recent first tries, under 75% right. */
static bool sym_is_weak(uint8_t si, uint8_t *pct)
{
    const uint8_t n = gCwLearn.recent_n[si];
    if (n < 3u) return false;
    const uint8_t ok = MT_Popcount64(gCwLearn.recent[si] & (uint8_t)((1u << n) - 1u));
    if (pct) *pct = (uint8_t)((ok * 100u) / n);
    return ok * 4u < n * 3u;
}

uint8_t MT_GetBlockingSym(void)
{
    uint8_t syms[MORSE_SYMBOLS];
    uint8_t lmin = 2u, lmax = MORSE_SYMBOLS;
    uint64_t smask = 0ULL;
    const uint8_t c   = (gCwCfg.train.course < CW_COURSE_COUNT) ? gCwCfg.train.course : 0u;
    const uint8_t len = CW_CorporaLoadCourse(c, gCwCfg.train.licw_carousel,
                                             gCwProg.custom_course, gCwProg.custom_len,
                                             syms, &lmin, &lmax, &smask);
    uint8_t worst = 0u, worst_pct = 101u;
    for (uint8_t i = 0u; i < gCwProg.lesson[c] && i < len; i++) {
        const int8_t si = MORSE_Index(syms[i]);
        uint8_t pct;
        if (si >= 0 && sym_is_weak((uint8_t)si, &pct) && pct < worst_pct) {
            worst_pct = pct;
            worst     = syms[i];
        }
    }
    return worst;
}

static void clear_mastery_windows(void)
{
    gCwProg.win        = 0ULL;
    gCwProg.win_n      = 0u;
    gCwProg.newest_win = 0u;
    gCwProg.newest_n   = 0u;
}

bool MT_UnlockNextLesson(void)
{
    CW_StoreSelectCourse(gCwCfg.train.course);
    uint8_t syms[MORSE_SYMBOLS];
    uint8_t lmin = 2u, lmax = MORSE_SYMBOLS;
    uint64_t smask = 0ULL;
    CW_CorporaLoadCourse(gCwCfg.train.course, gCwCfg.train.licw_carousel,
                         gCwProg.custom_course, gCwProg.custom_len,
                         syms, &lmin, &lmax, &smask);
    const uint8_t c = (gCwCfg.train.course < CW_COURSE_COUNT) ? gCwCfg.train.course : 0u;
    if (gCwProg.lesson[c] >= lmax)
        return false;
    gCwProg.lesson[c]           = CW_CorporaNextStop((uint8_t)(gCwProg.lesson[c] + 1u), lmax, smask);
    gCwProg.guided_step[c]      = GS_INTRO;
    gCwProg.guided_trial[c]     = 0u;
    gCwProg.guided_intro_idx[c] = 0u;
    clear_mastery_windows();
    (void)CW_StoreSaveProgress();
    return true;
}

void MT_SetLesson(uint8_t new_lesson)
{
    CW_StoreSelectCourse(gCwCfg.train.course);
    uint8_t syms[MORSE_SYMBOLS];
    uint8_t lmin = 2u, lmax = MORSE_SYMBOLS;
    uint64_t smask = 0ULL;
    CW_CorporaLoadCourse(gCwCfg.train.course, gCwCfg.train.licw_carousel,
                         gCwProg.custom_course, gCwProg.custom_len,
                         syms, &lmin, &lmax, &smask);
    if (new_lesson < lmin) new_lesson = lmin;
    if (new_lesson > lmax) new_lesson = lmax;
    const uint8_t c = (gCwCfg.train.course < CW_COURSE_COUNT) ? gCwCfg.train.course : 0u;
    if (gCwProg.lesson[c] != new_lesson) {
        gCwProg.lesson[c]           = new_lesson;
        gCwProg.guided_step[c]      = GS_INTRO;
        gCwProg.guided_trial[c]     = 0u;
        gCwProg.guided_intro_idx[c] = 0u;
        clear_mastery_windows();
        (void)CW_StoreSaveProgress();
    }
}

bool MT_IsInPracticeSet(uint8_t sym)
{
    for (uint8_t i = 0u; i < gCwProg.practice_len; i++) {
        if (gCwProg.practice_set[i] == sym)
            return true;
    }
    return false;
}

void MT_TogglePracticeSym(uint8_t sym)
{
    for (uint8_t i = 0u; i < gCwProg.practice_len; i++) {
        if (gCwProg.practice_set[i] == sym) {
            memmove(&gCwProg.practice_set[i], &gCwProg.practice_set[i + 1u],
                    gCwProg.practice_len - i - 1u);
            gCwProg.practice_len--;
            (void)CW_StoreSaveProgress();
            return;
        }
    }
    if (gCwProg.practice_len < CW_PRACTICE_MAX && MORSE_Index(sym) >= 0) {
        gCwProg.practice_set[gCwProg.practice_len++] = sym;
        (void)CW_StoreSaveProgress();
    }
}

/* ---- Internal Trainer Helpers ------------------------------------------- */
static uint32_t mt_rnd(mtrain_t *mt, uint32_t n)
{
    return (n > 1u) ? (CW_RngNext(&mt->rng) % n) : 0u;
}

static bool auto_pauses(const mtrain_t *mt)
{
    return mt->guided || mt->mode == MT_MODE_TODAY;
}

bool MT_IsIntro(const mtrain_t *mt)
{
    return mt->mode == MT_MODE_KOCH_LEARN || (mt->guided && mt->g_step == GS_INTRO) ||
           (mt->mode == MT_MODE_TODAY && mt->t_block == TB_INTRO);
}

/* The answer was on the screen, so keying it back says nothing about copying. */
static bool text_was_shown(const mtrain_t *mt)
{
    return mt->sight_drill ||
           ((mt->mode == MT_MODE_ECHO || mt->mode == MT_MODE_KOCH_ECHO) &&
            gCwCfg.train.echo_prompt != EPROMPT_SOUND);
}

/* ---- Review clock: counts finished Today sessions (no RTC on this radio) - */
static const uint8_t kBoxGap[6] = { 1u, 2u, 4u, 8u, 16u, 32u };

static uint8_t review_clock(void)
{
    return (uint8_t)((gCwLearn.today_serial % 255u) + 1u); /* 1..255, 0 = never */
}

static uint8_t review_age(uint8_t seen)
{
    return (uint8_t)((review_clock() + 255u - seen) % 255u);
}

static void learn_note_answer(uint8_t si, bool ok)
{
    cw_learn_t *L = &gCwLearn;
    L->recent[si] = (uint8_t)((L->recent[si] << 1) | (ok ? 1u : 0u));
    if (L->recent_n[si] < 8u) L->recent_n[si]++;
    if (!ok) {
        L->box[si]  = 0u;
        L->seen[si] = review_clock();
    } else if (L->seen[si] == 0u) {
        L->seen[si] = review_clock();
    } else if (review_age(L->seen[si]) >= kBoxGap[L->box[si]]) {
        if (L->box[si] < 5u) L->box[si]++;
        L->seen[si] = review_clock();
    }
}

static void learn_note_rt(uint8_t si, uint16_t ms)
{
    uint16_t v = (uint16_t)((ms + CW_RT_UNIT_MS / 2u) / CW_RT_UNIT_MS);
    if (v < 1u)   v = 1u;
    if (v > 250u) v = 250u;
    const uint8_t old = gCwLearn.rt20[si];
    gCwLearn.rt20[si] = old ? (uint8_t)((3u * old + v + 2u) / 4u) : (uint8_t)v;
}

static void learn_note_mix(uint8_t exp, uint8_t got, uint8_t w)
{
    cw_mixup_t *slot = &gCwLearn.mix[0];
    for (uint8_t i = 0u; i < CW_MIX_MAX; i++) {
        cw_mixup_t *m = &gCwLearn.mix[i];
        if (m->cnt && ((m->exp == exp && m->got == got) || (m->exp == got && m->got == exp))) {
            m->cnt = (m->cnt < 250u) ? (uint8_t)(m->cnt + w) : 250u;
            return;
        }
        if (m->cnt < slot->cnt) slot = m;
    }
    if (slot->cnt > w) {
        slot->cnt = (uint8_t)(slot->cnt - w); /* full: older, rarer pairs fade out */
        return;
    }
    slot->exp = exp;
    slot->got = got;
    slot->cnt = w;
}

static uint64_t lesson_symbol_mask(const mtrain_t *mt)
{
    uint64_t m = 0ULL;
    for (uint8_t i = 0u; i < mt->lesson && i < mt->course_len; i++) {
        const int8_t idx = MORSE_Index(mt->course_syms[i]);
        if (idx >= 0)
            m |= (1ULL << (uint8_t)idx);
    }
    return m;
}

static void init_adaptive_weights(mtrain_t *mt)
{
    const uint8_t n = mt->lesson;
    for (uint8_t i = 0u; i < MORSE_SYMBOLS; i++) {
        uint8_t w = (i < n && i + 5u >= n) ? (uint8_t)(7u + i - n) : 1u;
        if (i < n) {
            const int8_t si = MORSE_Index(mt->course_syms[i]);
            const uint8_t maxw = (n > 6u) ? n : 6u;
            if (si >= 0 && gCwProg.sym_weight[si] > 0u) {
                w = gCwProg.sym_weight[si];
                if (w > maxw) w = maxw;
            }
        }
        mt->weight[i] = w ? w : 1u;
    }
    mt->unseen_mask = (n >= 64u) ? ~0ULL : ((1ULL << n) - 1ULL);
}

static void load_active_course(mtrain_t *mt)
{
    const uint8_t c = (gCwCfg.train.course < CW_COURSE_COUNT) ? gCwCfg.train.course : 0u;
    CW_StoreSelectCourse(c);
    mt->course_len = CW_CorporaLoadCourse(c, gCwCfg.train.licw_carousel,
                                          gCwProg.custom_course, gCwProg.custom_len,
                                          mt->course_syms, &mt->lesson_min,
                                          &mt->lesson_max, &mt->stop_mask);
    uint8_t les = gCwProg.lesson[c];
    if (les < mt->lesson_min) les = mt->lesson_min;
    if (les > mt->lesson_max) les = mt->lesson_max;
    mt->lesson     = les;
    mt->newest_sym = (les > 0u) ? mt->course_syms[les - 1u] : 'K';
    init_adaptive_weights(mt);
}

/* Error weight plus a bonus for characters that are slow or currently weak */
static uint16_t draw_weight(const mtrain_t *mt, uint8_t i)
{
    uint16_t w = mt->weight[i];
    const int8_t si = MORSE_Index(mt->course_syms[i]);
    if (si < 0) return w;
    const uint16_t rt = (uint16_t)(gCwLearn.rt20[si] * CW_RT_UNIT_MS);
    if (rt > MT_RT_TARGET_MS) {
        const uint16_t over = (uint16_t)(1u + (rt - MT_RT_TARGET_MS) / 300u);
        w = (uint16_t)(w + ((over > 3u) ? 3u : over));
    }
    if (sym_is_weak((uint8_t)si, NULL)) w = (uint16_t)(w + 3u);
    return w;
}

static uint8_t draw_koch_char(mtrain_t *mt)
{
    const uint8_t n = mt->lesson;
    if (n == 0u) return 'K';

    if (mt->adaptive_draw) {
        /* Opening pass: visit every unseen lesson char once in random order */
        if (mt->unseen_mask != 0ULL) {
            uint8_t avail = 0u;
            for (uint8_t i = 0u; i < n; i++)
                if ((mt->unseen_mask >> i) & 1ULL) avail++;
            if (avail > 0u) {
                uint8_t pick = (uint8_t)mt_rnd(mt, avail);
                for (uint8_t i = 0u; i < n; i++) {
                    if ((mt->unseen_mask >> i) & 1ULL) {
                        if (pick == 0u) {
                            mt->unseen_mask &= ~(1ULL << i);
                            return mt->course_syms[i];
                        }
                        pick--;
                    }
                }
            }
        }
        /* Weighted proportional draw */
        uint32_t sum = 0u;
        for (uint8_t i = 0u; i < n; i++)
            sum += draw_weight(mt, i);
        uint32_t p = mt_rnd(mt, sum ? sum : 1u);
        uint32_t acc = 0u;
        for (uint8_t i = 0u; i < n; i++) {
            acc += draw_weight(mt, i);
            if (p < acc)
                return mt->course_syms[i];
        }
        return mt->course_syms[n - 1u];
    }

    /* Standard Morserino-32 Koch draw: 2/3 full lesson, 1/3 newest third */
    uint8_t pick;
    if (gCwCfg.train.course != CW_COURSE_CUSTOM && n >= 3u && mt_rnd(mt, 3u) == 0u) {
        const uint8_t lo = (uint8_t)((2u * n) / 3u);
        pick = (uint8_t)(lo + mt_rnd(mt, (uint32_t)(n - lo)));
    } else {
        pick = (uint8_t)mt_rnd(mt, n);
    }

    /* Optional Boost Practice rejection sampling (3x / 8x) */
    if (gCwCfg.train.weak_boost > 0u && gCwProg.practice_len > 0u) {
        const uint8_t tries = (gCwCfg.train.weak_boost == 2u) ? 8u : 3u;
        for (uint8_t t = 0u; t < tries && !MT_IsInPracticeSet(mt->course_syms[pick]); t++)
            pick = (uint8_t)mt_rnd(mt, n);
    }
    return mt->course_syms[pick];
}

static uint8_t draw_random_subset_char(mtrain_t *mt, uint8_t subset)
{
    uint8_t lo = 0u, hi = MORSE_SYMBOLS;
    switch (subset) {
        case ROPT_ALPHA:      lo = 0u;  hi = 26u; break;
        case ROPT_NUM:        lo = 26u; hi = 36u; break;
        case ROPT_PUNCT:      lo = 36u; hi = 45u; break;
        case ROPT_PROSIGN:    lo = 44u; hi = 51u; break;
        case ROPT_ALNUM:      lo = 0u;  hi = 36u; break;
        case ROPT_NUMPUNCT:   lo = 26u; hi = 45u; break;
        case ROPT_PUNCTPRO:   lo = 36u; hi = 51u; break;
        case ROPT_ALNUMPUNCT: lo = 0u;  hi = 45u; break;
        case ROPT_NUMPUNCTPRO:lo = 26u; hi = 51u; break;
        default:              lo = 0u;  hi = 51u; break;
    }

    /* Exact Morserino-32 Boost Practice weighting (3x Moderate / 8x Strong) */
    const uint8_t boost_w = (gCwCfg.train.weak_boost == 2u) ? 8u
                          : ((gCwCfg.train.weak_boost == 1u) ? 3u : 1u);
    if (boost_w > 1u && gCwProg.practice_len > 0u) {
        uint32_t sum = 0u;
        for (uint8_t i = lo; i < hi; i++)
            sum += MT_IsInPracticeSet(MORSE_SymAt(i)) ? boost_w : 1u;
        uint32_t p = mt_rnd(mt, sum);
        uint32_t acc = 0u;
        for (uint8_t i = lo; i < hi; i++) {
            acc += MT_IsInPracticeSet(MORSE_SymAt(i)) ? boost_w : 1u;
            if (p < acc)
                return MORSE_SymAt(i);
        }
    }
    return MORSE_SymAt((uint8_t)(lo + mt_rnd(mt, (uint32_t)(hi - lo))));
}

static uint8_t resolve_group_len(mtrain_t *mt)
{
    const uint8_t r = gCwCfg.train.rand_len;
    if (r >= 1u && r <= 6u)
        return r;
    if (r >= 7u && r <= 10u) {
        /* Morserino-32: 7->2..3, 8->2..4, 9->2..5, 10->2..6 */
        const uint8_t hi = (uint8_t)(r - 4u);
        return (uint8_t)(2u + mt_rnd(mt, (uint32_t)(hi - 1u)));
    }
    return 3u;
}

static uint8_t next_file_word(mtrain_t *mt, char *dst, uint8_t cap)
{
    if (gCwFileBusy) { /* USB upload is filling the shared buffer right now */
        dst[0] = '\0';
        return 0u;
    }
    if (mt->file_len == 0u || mt->file_gen != gCwFileGen) {
        mt->file_gen = gCwFileGen;
        mt->file_len = CW_StoreReadFileText(gCwFileBuf, sizeof(gCwFileBuf));
        mt->file_pos = 0u;
        /* Resume at bookmark word index */
        uint16_t skip = gCwProg.file_word_ptr;
        while (skip > 0u && mt->file_pos < mt->file_len) {
            while (mt->file_pos < mt->file_len && gCwFileBuf[mt->file_pos] <= ' ')
                mt->file_pos++;
            while (mt->file_pos < mt->file_len && gCwFileBuf[mt->file_pos] > ' ')
                mt->file_pos++;
            skip--;
        }
        if (mt->file_pos >= mt->file_len) {
            mt->file_pos = 0u;
            gCwProg.file_word_ptr = 0u;
        }
    }

    if (gCwCfg.train.randomize_file) {
        uint8_t skips = (uint8_t)mt_rnd(mt, 32u);
        while (skips-- > 0u) {
            while (mt->file_pos < mt->file_len && gCwFileBuf[mt->file_pos] <= ' ')
                mt->file_pos++;
            while (mt->file_pos < mt->file_len && gCwFileBuf[mt->file_pos] > ' ')
                mt->file_pos++;
            if (mt->file_pos >= mt->file_len)
                mt->file_pos = 0u;
        }
    }

    for (uint8_t wrap = 0u; wrap < 2u; wrap++) {
        while (mt->file_pos < mt->file_len && gCwFileBuf[mt->file_pos] <= ' ')
            mt->file_pos++;
        if (mt->file_pos >= mt->file_len) {
            mt->file_pos = 0u;
            gCwProg.file_word_ptr = 0u;
            continue;
        }
        uint8_t n = 0u;
        while (mt->file_pos < mt->file_len && gCwFileBuf[mt->file_pos] > ' ') {
            if (n + 1u < cap)
                dst[n++] = gCwFileBuf[mt->file_pos];
            mt->file_pos++;
        }
        dst[n] = '\0';
        gCwProg.file_word_ptr++;
        return n;
    }
    dst[0] = '\0';
    return 0u;
}

static void build_prompt_from_src(mtrain_t *mt, uint8_t src, uint8_t forced_len)
{
    char text[16] = "";
    const uint64_t mask = mt->koch_active ? lesson_symbol_mask(mt) : ~0ULL;

    if (src == TSRC_MIXED) {
        if (mt->koch_active) {
            const uint8_t r = (uint8_t)mt_rnd(mt, 3u);
            src = (r == 0u) ? TSRC_WORDS : ((r == 1u) ? TSRC_ABBREV : TSRC_RANDOM);
        } else {
            const uint8_t r = (uint8_t)mt_rnd(mt, 4u);
            src = (r == 0u) ? TSRC_WORDS : ((r == 1u) ? TSRC_ABBREV : ((r == 2u) ? TSRC_CALLS : TSRC_RANDOM));
        }
    }

    mt->prompt_len = 0u;

    if (src == TSRC_WORDS) {
        uint8_t min_l = 1u, max_l = 12u;
        if (gCwCfg.train.max_word_len >= 1u && gCwCfg.train.max_word_len <= 5u)
            max_l = (uint8_t)(gCwCfg.train.max_word_len + 1u);
        else if (gCwCfg.train.max_word_len == 6u)
            min_l = 4u;
        if (CW_CorporaPickWord(mask, min_l, max_l, &mt->rng, text, sizeof(text)) > 0u) {
            mt->prompt_len = MORSE_ParseText(text, gCwCfg.my_call, mt->prompt, MT_PROMPT_MAX);
            if (mt->prompt_len > 0u) return;
        }
        src = TSRC_RANDOM; /* fallback when early Koch lesson has no words */
    } else if (src == TSRC_ABBREV) {
        uint8_t max_l = (gCwCfg.train.max_abbr_len >= 1u && gCwCfg.train.max_abbr_len <= 5u)
                      ? (uint8_t)(gCwCfg.train.max_abbr_len + 1u) : 10u;
        if (CW_CorporaPickAbbrev(mask, 1u, max_l, &mt->rng, text, sizeof(text)) > 0u) {
            mt->prompt_len = MORSE_ParseText(text, gCwCfg.my_call, mt->prompt, MT_PROMPT_MAX);
            if (mt->prompt_len > 0u) return;
        }
        src = TSRC_RANDOM;
    } else if (src == TSRC_CALLS || src == TSRC_PREFIXES) {
        uint8_t max_l = (gCwCfg.train.max_call_len >= 1u && gCwCfg.train.max_call_len <= 4u)
                      ? (uint8_t)(gCwCfg.train.max_call_len + 2u) : 0u;
        CW_CorporaGenCall(gCwCfg.train.call_region, max_l, (src == TSRC_PREFIXES),
                          &mt->rng, text, sizeof(text), NULL, NULL);
        mt->prompt_len = MORSE_ParseText(text, gCwCfg.my_call, mt->prompt, MT_PROMPT_MAX);
        if (mt->prompt_len > 0u) return;
        src = TSRC_RANDOM;
    } else if (src == TSRC_FILE) {
        if (next_file_word(mt, text, sizeof(text)) > 0u) {
            mt->prompt_len = MORSE_ParseText(text, gCwCfg.my_call, mt->prompt, MT_PROMPT_MAX);
            if (mt->prompt_len > 0u) return;
        }
        src = TSRC_RANDOM;
    } else if (src == TSRC_PRACTICE) {
        const uint8_t len = forced_len ? forced_len : resolve_group_len(mt);
        if (gCwProg.practice_len > 0u) {
            for (uint8_t i = 0u; i < len && i < MT_PROMPT_MAX; i++)
                mt->prompt[mt->prompt_len++] = gCwProg.practice_set[mt_rnd(mt, gCwProg.practice_len)];
            return;
        }
        src = TSRC_RANDOM;
    }

    /* Random group (Koch or full subset) */
    const uint8_t len = forced_len ? forced_len : resolve_group_len(mt);
    for (uint8_t i = 0u; i < len && i < MT_PROMPT_MAX; i++) {
        mt->prompt[mt->prompt_len++] = mt->koch_active
            ? draw_koch_char(mt)
            : draw_random_subset_char(mt, gCwCfg.train.rand_subset);
    }
}

/* Wrapper that avoids identical back-to-back prompts when pool permits */
static void build_varied_prompt(mtrain_t *mt, uint8_t src, uint8_t forced_len)
{
    const bool allow_dedup = (mt->lesson >= 3u || !mt->koch_active || src != TSRC_RANDOM);
    for (uint8_t tries = 0u; tries < 3u; tries++) {
        build_prompt_from_src(mt, src, forced_len);
        if (!allow_dedup || mt->prompt_len != mt->prev_prompt_len ||
            memcmp(mt->prompt, mt->prev_prompt, mt->prompt_len) != 0)
            break;
    }
    mt->prev_prompt_len = mt->prompt_len;
    if (mt->prompt_len > 0u)
        memcpy(mt->prev_prompt, mt->prompt, mt->prompt_len);
}

/* Time spent paused does not count against the blocks of a Today session */
static void begin_pause(mtrain_t *mt, uint32_t now_ms)
{
    mt->pause_ms = now_ms ? now_ms : 1u;
    mt->rt_armed = false;
}

static void end_pause(mtrain_t *mt, uint32_t now_ms)
{
    if (mt->pause_ms == 0u) return;
    const uint32_t d = now_ms - mt->pause_ms;
    mt->t_block_ms      += d;
    mt->t_lesson_end_ms += d;
    mt->pause_ms         = 0u;
}

static void clear_answer(mtrain_t *mt)
{
    mt->answer_len  = 0u;
    mt->cur_code    = 1u;
    mt->cur_depth   = 0u;
    mt->cur_dahs    = 0u;
    mt->cur_pat[0]  = '\0';
    mt->e_streak    = 0u;
    mt->joined_hint = false;
    mt->verdict     = MT_VERDICT_NONE;
    mt->wrong_mask  = 0u;
    mt->exp_sym     = 0u;
    mt->got_sym     = 0u;
}

static void record_heard(const uint8_t *syms, uint8_t len)
{
    for (uint8_t i = 0u; i < len; i++) {
        const int8_t idx = MORSE_Index(syms[i]);
        if (idx >= 0 && gCwProg.heard[idx] < 0xFFFFu)
            gCwProg.heard[idx]++;
    }
}

/* Configure local player timing & play current prompt */
static void play_current_prompt(mtrain_t *mt, bool repeat_3x, uint32_t now_ms)
{
    end_pause(mt, now_ms);
    uint8_t wdbl_ics = 0u;
    if (mt->wdbl_pass == 1u) {
        if (gCwCfg.train.word_doubler == WDBL_LESS_ICS) wdbl_ics = 1u;
        else if (gCwCfg.train.word_doubler == WDBL_TRUE_WPM) wdbl_ics = 2u;
    }

    MPLAY_SetTiming(&mt->player, mt->sess_listen_wpm, mt->sess_pace_wpm,
                    gCwCfg.train.manual_spacing != 0u,
                    gCwCfg.train.ics_dits, gCwCfg.train.iws_dits,
                    wdbl_ics, gCwCfg.pitch_hz, gCwCfg.tone_shift);

    const bool is_echo = (mt->mode == MT_MODE_ECHO || mt->mode == MT_MODE_KOCH_ECHO ||
                          (mt->guided && (mt->g_step == GS_DRILL || mt->g_step == GS_ECHO_WARM ||
                                          mt->g_step == GS_WORDS_WARM || mt->g_step == GS_MASTER_CHAR ||
                                          mt->g_step >= GS_STAGE_GRP3)));
    const bool silent = mt->sight_drill || (is_echo && !mt->guided && gCwCfg.train.echo_prompt == EPROMPT_TEXT);

    if (mt->need_preamble && !silent) {
        mt->need_preamble = false;
        MPLAY_StartText(&mt->player, "VVV <KA>", NULL, false, now_ms);
        mt->state = MT_ST_PLAY;
        mt->dirty = true;
        return;
    }

    uint8_t seq[MPLAY_MAX_SYMS];
    uint8_t slen = 0u;
    if (repeat_3x && mt->prompt_len == 1u) {
        seq[0] = mt->prompt[0];
        seq[1] = ' ';
        seq[2] = mt->prompt[0];
        seq[3] = ' ';
        seq[4] = mt->prompt[0];
        slen   = 5u;
    } else {
        slen = (mt->prompt_len <= MPLAY_MAX_SYMS) ? mt->prompt_len : MPLAY_MAX_SYMS;
        memcpy(seq, mt->prompt, slen);
    }

    record_heard(mt->prompt, mt->prompt_len);
    MPLAY_StartSyms(&mt->player, seq, slen, silent, now_ms);
    mt->state = MT_ST_PLAY;
    mt->dirty = true;
}

/* Prompt without word spaces (they are not graded); map[i] = position in prompt */
static uint8_t compact_prompt(const mtrain_t *mt, uint8_t *out, uint8_t *map)
{
    uint8_t n = 0u;
    for (uint8_t i = 0u; i < mt->prompt_len; i++) {
        if (mt->prompt[i] == ' ') continue;
        if (out) out[n] = mt->prompt[i];
        if (map) map[n] = i;
        n++;
    }
    return n;
}

/* ---- Exact Levenshtein Grading + Alt2 Split-Letter Joining -------------- */
static uint8_t levenshtein_grade(const uint8_t *exp, uint8_t elen,
                                 const uint8_t *got, uint8_t glen,
                                 uint16_t *wrong_mask_out,
                                 uint8_t *exp_sym_out, uint8_t *got_sym_out)
{
    uint8_t dp[MT_PROMPT_MAX + 1u][MT_ANSWER_MAX + 1u];
    for (uint8_t i = 0u; i <= elen; i++) dp[i][0] = i;
    for (uint8_t j = 0u; j <= glen; j++) dp[0][j] = j;

    for (uint8_t i = 1u; i <= elen; i++) {
        for (uint8_t j = 1u; j <= glen; j++) {
            const uint8_t cost = (exp[i - 1u] == got[j - 1u]) ? 0u : 1u;
            uint8_t m = (uint8_t)(dp[i - 1u][j - 1u] + cost);
            if (dp[i - 1u][j] + 1u < m) m = (uint8_t)(dp[i - 1u][j] + 1u);
            if (dp[i][j - 1u] + 1u < m) m = (uint8_t)(dp[i][j - 1u] + 1u);
            dp[i][j] = m;
        }
    }

    uint16_t wmask = 0u;
    uint8_t  first_exp = 0u, first_got = 0u;
    uint8_t  i = elen, j = glen;
    while (i > 0u || j > 0u) {
        if (i > 0u && j > 0u) {
            const uint8_t cost = (exp[i - 1u] == got[j - 1u]) ? 0u : 1u;
            if (dp[i][j] == dp[i - 1u][j - 1u] + cost) {
                if (cost) {
                    wmask |= (uint16_t)(1u << (i - 1u));
                    first_exp = exp[i - 1u];
                    first_got = got[j - 1u];
                }
                i--; j--;
                continue;
            }
        }
        if (i > 0u && dp[i][j] == dp[i - 1u][j] + 1u) {
            wmask |= (uint16_t)(1u << (i - 1u));
            first_exp = exp[i - 1u];
            first_got = 0u;
            i--;
        } else {
            if (i > 0u) wmask |= (uint16_t)(1u << (i - 1u));
            first_exp = (i > 0u) ? exp[i - 1u] : 0u;
            first_got = got[j - 1u];
            j--;
        }
    }

    if (wrong_mask_out) *wrong_mask_out = wmask;
    if (exp_sym_out)    *exp_sym_out    = first_exp;
    if (got_sym_out)    *got_sym_out    = first_got;
    return dp[elen][glen];
}

/* Alt2 v9.00 Split-Letter Join Recovery:
 * If the operator paused slightly too long inside a letter (e.g. keyed "- -" instead of "M"),
 * try merging adjacent answer symbols whose element streams match prompt[i] verbatim! */
static bool try_join_answer(mtrain_t *mt, const uint8_t *exp, uint8_t elen)
{
    if (mt->answer_len <= elen || elen == 0u)
        return false;

    uint8_t ai = 0u;
    uint32_t joined_gap_sum = 0u;
    uint8_t  joined_cnt     = 0u;
    const uint32_t dit_ms   = CWK_DitMs(mt->sess_key_wpm);
    const uint32_t max_join = dit_ms * 7u;

    for (uint8_t pi = 0u; pi < elen; pi++) {
        const uint8_t target_code = MORSE_Encode(exp[pi]);
        const uint8_t target_len  = MORSE_CodeLen(target_code);
        if (target_len == 0u || ai >= mt->answer_len)
            return false;

        uint8_t acc_code = 1u;
        uint8_t acc_len  = 0u;
        uint8_t pieces   = 0u;

        while (ai < mt->answer_len && acc_len < target_len) {
            if (pieces > 0u) {
                const uint32_t g_ms = (uint32_t)mt->gap8[ai] * 8u;
                if (g_ms >= max_join)
                    return false;
                joined_gap_sum += g_ms;
                joined_cnt++;
            }
            const uint8_t c = MORSE_Encode(mt->answer[ai]);
            const uint8_t l = MORSE_CodeLen(c);
            if (l == 0u || acc_len + l > target_len)
                return false;
            acc_code = (uint8_t)((acc_code << l) | (c & ((1u << l) - 1u)));
            acc_len  = (uint8_t)(acc_len + l);
            ai++;
            pieces++;
        }
        if (acc_len != target_len || acc_code != target_code)
            return false;
    }

    if (ai != mt->answer_len || joined_cnt == 0u)
        return false;

    /* Exact match after joining! Adapt learner space16 toward the observed split gap. */
    const uint32_t avg_ms = joined_gap_sum / joined_cnt;
    uint32_t g16 = (avg_ms * 16u) / (dit_ms ? dit_ms : 60u);
    if (g16 > 64u) g16 = 64u;
    mt->space16 = (uint16_t)((mt->space16 + 3u * g16) / 4u);
    mt->joined_hint = true;
    return true;
}

static uint32_t learner_char_gap_ms(const mtrain_t *mt)
{
    uint32_t c16 = mt->char16;
    if (c16 < 2u * mt->space16) c16 = 2u * mt->space16;
    uint32_t g16 = (mt->space16 + c16) / 2u;
    if (g16 < 40u) g16 = 40u; /* min 2.5 dits */
    if (g16 > 80u) g16 = 80u; /* max 5.0 dits */
    return (CWK_DitMs(mt->sess_key_wpm) * g16) / 16u;
}

static void update_weights_on_result(mtrain_t *mt, bool right)
{
    if (!mt->koch_active || !mt->adaptive_draw || text_was_shown(mt))
        return;
    const uint8_t n = mt->lesson;
    if (right) {
        for (uint8_t p = 0u; p < mt->prompt_len; p++) {
            for (uint8_t k = 0u; k < n; k++) {
                if (mt->course_syms[k] == mt->prompt[p] && mt->weight[k] > 1u) {
                    mt->weight[k]--;
                    const int8_t si = MORSE_Index(mt->course_syms[k]);
                    if (si >= 0) gCwProg.sym_weight[si] = mt->weight[k];
                }
            }
        }
    } else {
        /* First missed symbol: +4, immediate neighbors: +2, capped at lesson size n */
        uint8_t first = 0u;
        while (first < mt->prompt_len && ((mt->wrong_mask >> first) & 1u) == 0u)
            first++;
        if (first >= mt->prompt_len) first = 0u;

        for (uint8_t k = 0u; k < n; k++) {
            if (mt->course_syms[k] == mt->prompt[first]) {
                uint16_t nw = (uint16_t)mt->weight[k] + 4u;
                mt->weight[k] = (uint8_t)((nw > n) ? n : nw);
                const int8_t si = MORSE_Index(mt->course_syms[k]);
                if (si >= 0) gCwProg.sym_weight[si] = mt->weight[k];
            }
            if ((first > 0u && mt->course_syms[k] == mt->prompt[first - 1u] &&
                 mt->prompt[first - 1u] != mt->prompt[first]) ||
                (first + 1u < mt->prompt_len && mt->course_syms[k] == mt->prompt[first + 1u] &&
                 mt->prompt[first + 1u] != mt->prompt[first]))
            {
                uint16_t nw = (uint16_t)mt->weight[k] + 2u;
                mt->weight[k] = (uint8_t)((nw > n) ? n : nw);
                const int8_t si = MORSE_Index(mt->course_syms[k]);
                if (si >= 0) gCwProg.sym_weight[si] = mt->weight[k];
            }
        }
    }
}

/* Periodic auto-save every 10 first-try prompts so power-off never loses progress */
static void auto_save_tick(mtrain_t *mt)
{
    if (++mt->auto_save_cnt < 10u)
        return;
    mt->auto_save_cnt = 0u;
    if (mt->guided) {
        const uint8_t c = (gCwCfg.train.course < CW_COURSE_COUNT) ? gCwCfg.train.course : 0u;
        gCwProg.guided_step[c]      = mt->g_step;
        gCwProg.guided_trial[c]     = mt->g_trial;
        gCwProg.guided_intro_idx[c] = mt->g_intro_idx;
    }
    (void)CW_StoreSaveProgress();
    if ((mt->sess_done / 10u) & 1u)
        (void)CW_StoreSaveLearn();
}

/* Follow the learner's results: closer characters when copying is easy, wider when not */
static void auto_pace_note(mtrain_t *mt, bool right)
{
    if (!gCwLearnCfg.auto_pace || !gCwCfg.train.save_progress || /* a guest never changes your pace */
        gCwCfg.train.manual_spacing || !auto_pauses(mt) ||
        compact_prompt(mt, NULL, NULL) < 2u)
        return;
    cw_learn_t *L = &gCwLearn;
    L->pace_bits = (uint16_t)((L->pace_bits << 1) | (right ? 1u : 0u));
    if (L->pace_n < MT_PACE_WIN) L->pace_n++;
    if (L->pace_n < MT_PACE_WIN) return;

    const uint8_t ok = MT_Popcount64(L->pace_bits & ((1u << MT_PACE_WIN) - 1u));
    uint8_t pace = gCwCfg.train.pace_wpm;
    if (ok + 1u >= MT_PACE_WIN && pace < gCwCfg.train.listen_wpm) pace++;
    else if (ok * 5u < MT_PACE_WIN * 3u && pace > 5u)             pace--;
    else return;
    gCwCfg.train.pace_wpm = pace;
    mt->sess_pace_wpm     = pace;
    mt->pace_dirty        = true;
    L->pace_n             = 0u;
    L->pace_bits          = 0u;
}

static void record_first_try_stats(mtrain_t *mt, bool right, bool is_timeout)
{
    if (mt->attempt > 0u)
        return; /* retries never pollute first-try stats */
    if (mt->sight_drill) {
        auto_save_tick(mt);
        return; /* sending drill: the answer was on the screen */
    }
    if (!auto_pauses(mt) && is_timeout)
        return; /* standalone timeout excluded (Alt2 rule) */

    mt->sess_done++;
    if (right) mt->sess_right++;
    else       mt->sess_errors++;
    if (text_was_shown(mt)) {
        auto_save_tick(mt);
        return; /* session accuracy only, never the copy scores */
    }

    gCwProg.total_prompts++;
    if (right) {
        gCwProg.total_right++;
        gCwProg.cur_streak++;
        if (gCwProg.cur_streak > gCwProg.best_streak)
            gCwProg.best_streak = gCwProg.cur_streak;
    } else {
        gCwProg.cur_streak = 0u;
    }

    const bool in_test = (mt->mode == MT_MODE_TODAY && mt->t_block == TB_TEST);
    for (uint8_t i = 0u; i < mt->prompt_len; i++) {
        const int8_t si = MORSE_Index(mt->prompt[i]);
        if (si < 0) continue;
        const bool sym_ok = right || (((mt->wrong_mask >> i) & 1u) == 0u);
        if (gCwProg.tries[si] >= 255u) {
            gCwProg.tries[si] = 128u;
            gCwProg.right[si] >>= 1;
        }
        gCwProg.tries[si]++;
        if (sym_ok && gCwProg.right[si] < gCwProg.tries[si])
            gCwProg.right[si]++;
        learn_note_answer((uint8_t)si, sym_ok);
        if (in_test) {
            mt->t_test_all++;
            if (sym_ok) mt->t_test_ok++;
        }

        if (mt->koch_active) {
            gCwProg.win = (gCwProg.win << 1) | (sym_ok ? 1ULL : 0ULL);
            if (gCwProg.win_n < MT_WIN_MAX)
                gCwProg.win_n++;
            if (mt->prompt[i] == mt->newest_sym) {
                gCwProg.newest_win = (gCwProg.newest_win << 1) | (sym_ok ? 1u : 0u);
                if (gCwProg.newest_n < MT_NEWEST_WIN_MAX)
                    gCwProg.newest_n++;
            }
        }
    }

    /* Recognition time: only single characters keyed right at the first try */
    if (right && mt->prompt_len == 1u && mt->rt_ms > 0u && !mt->choice) {
        const int8_t si = MORSE_Index(mt->prompt[0]);
        if (si >= 0) learn_note_rt((uint8_t)si, mt->rt_ms);
        mt->t_rt_sum += mt->rt_ms;
        mt->t_rt_n++;
    }

    /* Mix-ups inside the lesson; a listening check can't be a keying slip, so it counts double */
    if (!right && !is_timeout && mt->koch_active && mt->exp_sym != mt->got_sym) {
        const uint64_t lm = lesson_symbol_mask(mt);
        const int8_t e = MORSE_Index(mt->exp_sym), g = MORSE_Index(mt->got_sym);
        if (e >= 0 && g >= 0 && ((lm >> (uint8_t)e) & 1ULL) && ((lm >> (uint8_t)g) & 1ULL))
            learn_note_mix(mt->exp_sym, mt->got_sym, mt->choice ? 2u : 1u);
    }

    auto_pace_note(mt, right);

    if (mt->koch_active && !mt->guided)
        mt->recommend_next = (mt->lesson < mt->lesson_max) && MT_IsPassing(true);

    auto_save_tick(mt);
}

/* ---- Smart Coach Recommendation Engine ---------------------------------- */
static uint8_t collect_weak_chars(const mtrain_t *mt, uint8_t *out_syms, uint8_t max_out,
                                  uint8_t *worst_pct_out)
{
    uint8_t cnt = 0u;
    uint8_t best_pct = 100u;
    uint8_t limit = mt->koch_active ? mt->lesson : mt->course_len;
    if (limit > mt->course_len) limit = mt->course_len;

    for (uint8_t i = 0u; i < limit; i++) {
        const uint8_t sym = mt->course_syms[i];
        const int8_t  si  = MORSE_Index(sym);
        if (si < 0 || gCwProg.tries[si] < 5u) continue;
        const uint8_t pct = (uint8_t)((gCwProg.right[si] * 100u) / gCwProg.tries[si]);
        if (pct < 82u) {
            if (pct < best_pct) best_pct = pct;
            if (cnt < max_out) out_syms[cnt++] = sym;
        }
    }
    if (worst_pct_out) *worst_pct_out = best_pct;
    return cnt;
}

void MT_ComputeRecommendation(mtrain_t *mt)
{
    const uint8_t wpct  = MT_GetWindowPct();
    const uint8_t acc   = mt->sess_done ? (uint8_t)((mt->sess_right * 100u) / mt->sess_done) : wpct;
    uint8_t weak[6];
    uint8_t worst_pct = 100u;
    const uint8_t nweak = collect_weak_chars(mt, weak, 5u, &worst_pct);

    /* 0. Today session finished (or ended early) */
    if (mt->mode == MT_MODE_TODAY) {
        const uint8_t blk = MT_GetBlockingSym();
        if (mt->lesson >= 20u && mt->t_block == TB_DONE && mt->t_result.acc_pct >= 80u) {
            mt->rec_kind = MT_REC_TRY_QSO;
            strcpy(mt->rec_title,  "TRY THE QSO BOT");
            sprintf(mt->rec_reason, "YOU KNOW %u CHARACTERS", (unsigned)mt->lesson);
            strcpy(mt->rec_btn,    "QSOBOT");
            return;
        }
        mt->rec_kind = MT_REC_TODAY_DONE;
        strcpy(mt->rec_title, (mt->t_block == TB_DONE) ? "REST, MORE TOMORROW" : "FINISH TODAY'S SET");
        if (blk) {
            char lb[6];
            MORSE_Label(blk, lb, sizeof(lb));
            sprintf(mt->rec_reason, "WORK ON %s TO PASS", lb);
        } else if (gCwProg.win_n < MT_WIN_MAX) {
            sprintf(mt->rec_reason, "%u MORE ANSWERS TO JUDGE", (unsigned)(MT_WIN_MAX - gCwProg.win_n));
        } else {
            sprintf(mt->rec_reason, "L%u: %u%%, NEXT CHAR AT 90%%", (unsigned)mt->lesson, (unsigned)wpct);
        }
        strcpy(mt->rec_btn, "AGAIN");
        return;
    }

    /* 1. Guided Course milestone: seamlessly guide right into next step / new char! */
    if (mt->guided) {
        mt->rec_kind = MT_REC_GUIDED_NEXT;
        if (mt->g_step == GS_INTRO) {
            char lb[6], pat[9];
            MORSE_Label(mt->newest_sym, lb, sizeof(lb));
            MORSE_Pattern(mt->newest_sym, pat, sizeof(pat));
            sprintf(mt->rec_title, "LEARN '%s' %s", lb, pat);
            sprintf(mt->rec_reason, "LESSON %u UNLOCKED!", (unsigned)mt->lesson);
            strcpy(mt->rec_btn, "LEARN");
        } else if (mt->g_step >= GS_STAGE_GRP3 && mt->g_step <= GS_STAGE_MIXED) {
            if (mt->g_step == GS_STAGE_MIXED) {
                mt->rec_kind = MT_REC_TRY_QSO;
                strcpy(mt->rec_title,  "TRY LIVE QSO BOT");
                strcpy(mt->rec_reason, "COURSE COMPLETE!");
                strcpy(mt->rec_btn,    "QSOBOT");
            } else {
                strcpy(mt->rec_title,  "NEXT FLUENCY STAGE");
                strcpy(mt->rec_reason, "REAL WORDS & SPEED");
                strcpy(mt->rec_btn,    "NEXT");
            }
        } else {
            sprintf(mt->rec_title, "CONTINUE LESSON %u", (unsigned)mt->lesson);
            strcpy(mt->rec_reason, "RESUMES RIGHT HERE");
            strcpy(mt->rec_btn,    "CONT");
        }
        return;
    }

    /* 2. Koch passing (>=90% of 50 & >=80% newest) -> Unlock & Learn next char! */
    if (mt->koch_active && mt->lesson < mt->lesson_max && MT_IsPassing(true)) {
        const uint8_t next_l = CW_CorporaNextStop((uint8_t)(mt->lesson + 1u), mt->lesson_max, mt->stop_mask);
        char lb[6];
        MORSE_Label(mt->course_syms[next_l - 1u], lb, sizeof(lb));
        mt->rec_kind = MT_REC_UNLOCK_LEARN;
        sprintf(mt->rec_title,  "ADD '%s' & LEARN", lb);
        sprintf(mt->rec_reason, "WIN %u%% HIT! READY", (unsigned)wpct);
        strcpy(mt->rec_btn,     "UNLOCK");
        return;
    }

    /* 3. Weak characters dragging accuracy below 80% -> targeted drill! */
    if (nweak > 0u && worst_pct < 80u && gCwCfg.train.source != TSRC_PRACTICE) {
        mt->rec_kind = MT_REC_DRILL_WEAK;
        strcpy(mt->rec_title, "DRILL WEAK:");
        for (uint8_t i = 0u; i < nweak && i < 4u; i++) {
            char lb[6];
            MORSE_Label(weak[i], lb, sizeof(lb));
            if (strlen(mt->rec_title) + strlen(lb) + 1u < sizeof(mt->rec_title)) {
                strcat(mt->rec_title, " ");
                strcat(mt->rec_title, lb);
            }
        }
        char wlb[6];
        MORSE_Label(weak[0], wlb, sizeof(wlb));
        sprintf(mt->rec_reason, "LOWEST %s (%u%%) FIX IT", wlb, (unsigned)worst_pct);
        strcpy(mt->rec_btn, "DRILL");
        return;
    }

    /* 4. Full alphabet mastered -> bump Farnsworth pace OR try QSO Bot! */
    if (mt->lesson >= mt->lesson_max && wpct >= 88u) {
        if (gCwCfg.train.pace_wpm < gCwCfg.train.listen_wpm) {
            mt->rec_kind = MT_REC_PACE_UP;
            sprintf(mt->rec_title,  "PACE UP -> %u WPM", (unsigned)(gCwCfg.train.pace_wpm + 1u));
            strcpy(mt->rec_reason,  "CLOSE FARNSWORTH GAP");
            strcpy(mt->rec_btn,     "FASTER");
        } else {
            mt->rec_kind = MT_REC_TRY_QSO;
            strcpy(mt->rec_title,  "TRY LIVE QSO BOT");
            strcpy(mt->rec_reason, "READY FOR ON-AIR CW!");
            strcpy(mt->rec_btn,    "QSOBOT");
        }
        return;
    }

    /* 5. High accuracy on random chars (lesson >= 6) -> suggest real words for variety! */
    if (mt->lesson >= 6u && acc >= 88u && gCwCfg.train.source == TSRC_RANDOM &&
        (mt->mode == MT_MODE_ECHO || mt->mode == MT_MODE_GEN))
    {
        mt->rec_kind = MT_REC_TRY_WORDS;
        strcpy(mt->rec_title,  "TRY REAL WORDS");
        strcpy(mt->rec_reason, "GREAT ACC! MIX IT UP");
        strcpy(mt->rec_btn,    "WORDS");
        return;
    }

    /* 6. Default: keep building mastery window with clear remaining count */
    mt->rec_kind = MT_REC_CONTINUE;
    if (mt->koch_active) {
        sprintf(mt->rec_title, "CONTINUE L%u ECHO", (unsigned)mt->lesson);
        const uint8_t blk = MT_GetBlockingSym();
        if (gCwProg.win_n < MT_WIN_MAX) {
            sprintf(mt->rec_reason, "%u MORE FOR 50-WIN", (unsigned)(MT_WIN_MAX - gCwProg.win_n));
        } else if (blk && window_passing(true)) {
            char lb[6];
            MORSE_Label(blk, lb, sizeof(lb));
            sprintf(mt->rec_reason, "WORK ON %s TO PASS", lb);
        } else
            sprintf(mt->rec_reason, "WIN %u%% -> AIM 90%%", (unsigned)wpct);
    } else {
        strcpy(mt->rec_title,  "ONE MORE ROUND");
        sprintf(mt->rec_reason, "SESSION ACC %u%%", (unsigned)acc);
    }
    strcpy(mt->rec_btn, "CONT");
}

static void save_guided_checkpoint(const mtrain_t *mt)
{
    if (!mt->guided) return;
    const uint8_t c = (gCwCfg.train.course < CW_COURSE_COUNT) ? gCwCfg.train.course : 0u;
    gCwProg.guided_step[c]      = mt->g_step;
    gCwProg.guided_trial[c]     = mt->g_trial;
    gCwProg.guided_intro_idx[c] = mt->g_intro_idx;
}

/* ---- Listening Check (answered on keys 1-4) ----------------------------- */
/* How alike two characters sound: element count difference plus differing elements,
 * lined up at the start or at the end, whichever fits better. */
static uint8_t code_distance(uint8_t a, uint8_t b)
{
    const uint8_t ca = MORSE_Encode(a), cb = MORSE_Encode(b);
    const uint8_t la = MORSE_CodeLen(ca), lb = MORSE_CodeLen(cb);
    if (la == 0u || lb == 0u) return 255u;
    const uint8_t ma = (uint8_t)(ca & ((1u << la) - 1u)), mb = (uint8_t)(cb & ((1u << lb) - 1u));
    const uint8_t common = (la < lb) ? la : lb;
    const uint8_t tail   = MT_Popcount64((uint8_t)(ma ^ mb) & ((1u << common) - 1u));
    const uint8_t head   = MT_Popcount64((uint8_t)((ma >> (la - common)) ^ (mb >> (lb - common))));
    return (uint8_t)(2u * (uint8_t)((la > lb) ? la - lb : lb - la) + ((tail < head) ? tail : head));
}

static uint8_t mix_count(uint8_t a, uint8_t b)
{
    for (uint8_t i = 0u; i < CW_MIX_MAX; i++) {
        const cw_mixup_t *m = &gCwLearn.mix[i];
        if (m->cnt && ((m->exp == a && m->got == b) || (m->exp == b && m->got == a)))
            return m->cnt;
    }
    return 0u;
}

/* Turn the current one-character prompt into a choice between it and the three
 * characters of this lesson that are most often confused with it or sound closest. */
static void make_choice(mtrain_t *mt)
{
    if (!gCwLearnCfg.listen_check || mt->lesson < 4u || mt->prompt_len != 1u)
        return;
    const uint8_t want = mt->prompt[0];
    uint64_t used = 0ULL;
    uint8_t  opt[4] = { want, 0u, 0u, 0u };
    for (uint8_t k = 1u; k < 4u; k++) {
        uint16_t best = 0xFFFFu;
        uint8_t  bi   = 0u;
        for (uint8_t i = 0u; i < mt->lesson; i++) {
            const uint8_t sym = mt->course_syms[i];
            if (sym == want || ((used >> i) & 1ULL)) continue;
            const uint8_t mc = mix_count(want, sym);
            /* known mix-ups first, then similar sound, random among equals */
            const uint16_t score = (uint16_t)((mc ? 0u : 64u + 8u * code_distance(want, sym)) + mt_rnd(mt, 8u));
            if (score < best) { best = score; bi = i; }
        }
        used  |= 1ULL << bi;
        opt[k] = mt->course_syms[bi];
    }
    for (uint8_t k = 3u; k > 0u; k--) {
        const uint8_t j = (uint8_t)mt_rnd(mt, (uint32_t)k + 1u);
        const uint8_t t = opt[k];
        opt[k] = opt[j];
        opt[j] = t;
    }
    memcpy(mt->ch_opt, opt, sizeof(opt));
    mt->choice = true;
}

/* ---- Today Session ------------------------------------------------------- */
static void prepare_next_prompt(mtrain_t *mt, uint32_t now_ms);

static void today_set_block(mtrain_t *mt, mt_today_t block, uint32_t now_ms)
{
    mt->t_block    = block;
    mt->t_cnt      = 0u;
    mt->t_block_ms = now_ms;
}

static void today_begin(mtrain_t *mt, uint32_t now_ms)
{
    today_set_block(mt, TB_REVIEW, now_ms);
    mt->t_asked         = 0ULL;
    mt->t_lesson_end_ms = 0u;
    mt->t_timeouts      = 0u;
    mt->t_counted       = false;
    mt->t_test_all      = 0u;
    mt->t_test_ok       = 0u;
    mt->t_rt_sum        = 0u;
    mt->t_rt_n          = 0u;
    mt->sess_done       = 0u;
    mt->sess_right      = 0u;
    mt->sess_errors     = 0u;
    mt->g_learn_streak  = 0u;
    mt->recommend_next  = false;
    memset(&mt->t_result, 0, sizeof(mt->t_result));
    clear_answer(mt);
    mt->prompt_len = 0u;
    strcpy(mt->step_title, "TODAY'S SESSION");
    strcpy(mt->hint_line, "REVIEW FIRST");
    mt->state        = MT_ST_STEP_DONE;
    mt->state_end_ms = now_ms + 1500u;
    mt->dirty        = true;
}

/* A session moves the review clock once it holds enough answers */
static void today_count_session(mtrain_t *mt)
{
    if (mt->mode != MT_MODE_TODAY || mt->t_counted || mt->sess_done < TD_COUNT_PROMPTS)
        return;
    mt->t_counted = true;
    gCwLearn.today_serial++;
}

static uint8_t pick_due(mtrain_t *mt)
{
    uint16_t best = 0u;
    uint8_t  bi   = 0u;
    for (uint8_t i = 0u; i < mt->lesson; i++) {
        const int8_t si = MORSE_Index(mt->course_syms[i]);
        if (si < 0 || ((mt->t_asked >> i) & 1ULL) || gCwProg.tries[si] == 0u) continue;
        uint16_t score;
        if (gCwLearn.seen[si] == 0u) {
            score = 512u;
        } else {
            const uint8_t age = review_age(gCwLearn.seen[si]), gap = kBoxGap[gCwLearn.box[si]];
            if (age < gap) continue;
            score = (uint16_t)(1u + 64u * (uint16_t)(age - gap) / gap);
            if (score > 500u) score = 500u;
        }
        score = (uint16_t)(score * 4u + mt_rnd(mt, 4u)); /* random among equals */
        if (score > best) { best = score; bi = (uint8_t)(i + 1u); }
    }
    if (bi == 0u) return 0u;
    mt->t_asked |= 1ULL << (bi - 1u);
    return mt->course_syms[bi - 1u];
}

static cw_mixup_t *top_mixup(const mtrain_t *mt)
{
    const uint64_t lm = lesson_symbol_mask(mt);
    cw_mixup_t *best = NULL;
    for (uint8_t i = 0u; i < CW_MIX_MAX; i++) {
        cw_mixup_t *m = &gCwLearn.mix[i];
        const int8_t e = MORSE_Index(m->exp), g = MORSE_Index(m->got);
        if (m->cnt < 2u || e < 0 || g < 0 || !((lm >> (uint8_t)e) & 1ULL) || !((lm >> (uint8_t)g) & 1ULL))
            continue;
        if (!best || m->cnt > best->cnt) best = m;
    }
    return best;
}

static bool build_phrase(mtrain_t *mt)
{
    const uint64_t lm = lesson_symbol_mask(mt);
    uint8_t seen = 0u;
    for (uint8_t i = 0u; i < sizeof(kPhrases) / sizeof(kPhrases[0]); i++) {
        bool ok = true;
        for (const char *c = kPhrases[i]; *c && ok; c++) {
            const int8_t si = MORSE_Index((uint8_t)*c);
            ok = (*c == ' ') || (si >= 0 && ((lm >> (uint8_t)si) & 1ULL));
        }
        if (ok && mt_rnd(mt, ++seen) == 0u)
            mt->prompt_len = MORSE_ParseText(kPhrases[i], NULL, mt->prompt, MT_PROMPT_MAX);
    }
    return seen > 0u;
}

static void today_ask_char(mtrain_t *mt, uint8_t sym, bool may_choose, uint32_t now_ms)
{
    mt->prompt[0]  = sym;
    mt->prompt_len = 1u;
    if (may_choose) make_choice(mt);
    play_current_prompt(mt, false, now_ms);
}

static void today_finish(mtrain_t *mt, uint32_t now_ms)
{
    if (mt->t_test_all > 0u) {
        uint32_t el = now_ms - mt->t_block_ms;
        if (el < 1000u) el = 1000u;
        const uint32_t cpm = ((uint32_t)mt->t_test_ok * 60000u + el / 2u) / el;
        uint32_t rt = mt->t_rt_n ? (mt->t_rt_sum / mt->t_rt_n + CW_RT_UNIT_MS / 2u) / CW_RT_UNIT_MS : 0u;
        if (rt > 250u) rt = 250u;
        mt->t_result.acc_pct  = (uint8_t)((mt->t_test_ok * 100u) / mt->t_test_all);
        mt->t_result.pace_wpm = mt->sess_pace_wpm;
        mt->t_result.rt20     = (uint8_t)rt;
        mt->t_result.cpm      = (uint8_t)((cpm > 255u) ? 255u : cpm);
        gCwLearn.hist[gCwLearn.hist_n % CW_HIST_MAX] = mt->t_result;
        /* keep the ring position valid when the counter wraps */
        gCwLearn.hist_n = (gCwLearn.hist_n == 0xFFFFu) ? (uint16_t)(CW_HIST_MAX * 2u)
                                                       : (uint16_t)(gCwLearn.hist_n + 1u);
    }
    today_set_block(mt, TB_DONE, now_ms);
    today_count_session(mt);
    strcpy(mt->step_title, "TODAY DONE!");
    MT_ComputeRecommendation(mt);
    mt->state = MT_ST_SUMMARY;
    mt->dirty = true;
    (void)CW_StoreSaveProgress();
    (void)CW_StoreSaveLearn();
    if (gCwCfg.train.confirm_tone) MPLAY_ChimeLevelUp(&mt->player, now_ms);
}

static void today_next(mtrain_t *mt, uint32_t now_ms)
{
    const uint8_t c = (gCwCfg.train.course < CW_COURSE_COUNT) ? gCwCfg.train.course : 0u;
    end_pause(mt, now_ms);

    for (;;) {
        const uint32_t el = now_ms - mt->t_block_ms;
        switch (mt->t_block) {
            case TB_REVIEW: {
                const uint8_t sym = (mt->t_cnt < TD_REVIEW_MAX && el < TD_REVIEW_MS) ? pick_due(mt) : 0u;
                if (!sym) { today_set_block(mt, TB_MIX, now_ms); break; }
                mt->t_cnt++;
                sprintf(mt->step_title, "REVIEW %u", (unsigned)mt->t_cnt);
                strcpy(mt->hint_line, "LISTEN & KEY BACK");
                today_ask_char(mt, sym, (mt->t_cnt % 3u) == 0u, now_ms);
                return;
            }
            case TB_MIX: {
                static const uint8_t kOrder[4] = { 0x16u, 0x29u, 0x19u, 0x26u }; /* 3 of each */
                cw_mixup_t *m = top_mixup(mt);
                if (mt->t_cnt == 0u) {
                    if (!m) { today_set_block(mt, TB_INTRO, now_ms); break; }
                    mt->t_mix[0] = m->exp;
                    mt->t_mix[1] = m->got;
                    mt->t_ok     = 0u;
                    mt->g_trial  = kOrder[mt_rnd(mt, 4u)];
                }
                if (mt->t_cnt >= TD_MIX_PROMPTS) {
                    if (mt->t_ok + 1u >= TD_MIX_PROMPTS) {
                        for (uint8_t i = 0u; i < CW_MIX_MAX; i++) {
                            cw_mixup_t *k = &gCwLearn.mix[i];
                            if (k->exp == mt->t_mix[0] && k->got == mt->t_mix[1]) k->cnt /= 2u;
                        }
                    }
                    today_set_block(mt, TB_INTRO, now_ms);
                    break;
                }
                char a[6], b[6];
                MORSE_Label(mt->t_mix[0], a, sizeof(a));
                MORSE_Label(mt->t_mix[1], b, sizeof(b));
                sprintf(mt->step_title, "%s OR %s? %u/%u", a, b,
                        (unsigned)(mt->t_cnt + 1u), (unsigned)TD_MIX_PROMPTS);
                strcpy(mt->hint_line, "HEAR THE DIFFERENCE");
                const uint8_t sym = mt->t_mix[(mt->g_trial >> mt->t_cnt) & 1u];
                mt->t_cnt++;
                today_ask_char(mt, sym, false, now_ms);
                return;
            }
            case TB_INTRO: {
                if (mt->t_cnt == 0u) {
                    mt->t_cnt          = 1u;
                    mt->g_learn_streak = 0u;
                    mt->g_intro_idx    = (mt->lesson > mt->lesson_min)
                                       ? CW_CorporaPrevStop(mt->lesson, mt->lesson_min, mt->stop_mask) : 0u;
                }
                while (mt->g_intro_idx < mt->lesson) {
                    const int8_t si = MORSE_Index(mt->course_syms[mt->g_intro_idx]);
                    if (si >= 0 && gCwProg.tries[si] == 0u) break;
                    mt->g_intro_idx++;
                }
                if (mt->g_intro_idx < mt->lesson) {
                    mt->prompt[0]     = mt->course_syms[mt->g_intro_idx];
                    mt->prompt_len    = 1u;
                    mt->reveal_prompt = true;
                    sprintf(mt->step_title, "NEW CHAR (%u/%u)",
                            (unsigned)mt->g_learn_streak, (unsigned)MT_LEARN_STREAK);
                    strcpy(mt->hint_line, "KEY IT 3x IN A ROW");
                    play_current_prompt(mt, mt->g_learn_streak == 0u, now_ms);
                    return;
                }
                /* The Guided Course needs no second introduction of the same character */
                if (gCwProg.guided_step[c] == GS_INTRO) gCwProg.guided_step[c] = GS_LISTEN;
                if (mt->t_lesson_end_ms == 0u)
                    mt->t_lesson_end_ms = now_ms + TD_LESSON_MS;
                else if ((int32_t)(mt->t_lesson_end_ms - now_ms) < (int32_t)TD_LESSON_MIN_MS)
                    mt->t_lesson_end_ms = now_ms + TD_LESSON_MIN_MS;
                today_set_block(mt, TB_LESSON, now_ms);
                break;
            }
            case TB_LESSON: {
                if (mt->lesson < mt->lesson_max && MT_IsPassing(true) && MT_UnlockNextLesson()) {
                    (void)CW_StoreSaveLearn();
                    load_active_course(mt);
                    mt->recommend_next = false;
                    today_set_block(mt, TB_INTRO, now_ms);
                    sprintf(mt->step_title, "LEVEL UP! L%u", (unsigned)mt->lesson);
                    mt->prompt_len   = 0u;
                    mt->state        = MT_ST_STEP_DONE;
                    mt->state_end_ms = now_ms + 1800u;
                    mt->dirty        = true;
                    if (gCwCfg.train.confirm_tone) MPLAY_ChimeLevelUp(&mt->player, now_ms);
                    return;
                }
                if ((int32_t)(now_ms - mt->t_lesson_end_ms) >= 0) {
                    today_set_block(mt, TB_WORDS, now_ms);
                    break;
                }
                mt->t_cnt++;
                const uint8_t blk = MT_GetBlockingSym();
                sprintf(mt->step_title, "LESSON %u %u%%", (unsigned)mt->lesson, (unsigned)MT_GetWindowPct());
                if (blk) {
                    char lb[6];
                    MORSE_Label(blk, lb, sizeof(lb));
                    sprintf(mt->hint_line, "WORK ON %s TO PASS", lb);
                } else {
                    strcpy(mt->hint_line, "90% OF 50 TO UNLOCK");
                }
                if ((mt->t_cnt & 3u) == 0u) {
                    build_varied_prompt(mt, TSRC_RANDOM, 1u);
                    make_choice(mt);
                } else if (mt->lesson >= mt->lesson_max) {
                    static const uint8_t kSrc[3] = { TSRC_RANDOM, TSRC_CALLS, TSRC_WORDS };
                    build_varied_prompt(mt, kSrc[mt->t_cnt % 3u], 3u);
                } else {
                    const uint32_t roll = mt_rnd(mt, 10u);
                    if (mt->lesson >= 5u && roll < 3u)
                        build_varied_prompt(mt, (roll == 0u) ? TSRC_ABBREV : TSRC_WORDS, 2u);
                    else
                        build_varied_prompt(mt, TSRC_RANDOM, (mt->lesson >= 4u && roll < 6u) ? 2u : 1u);
                }
                play_current_prompt(mt, false, now_ms);
                return;
            }
            case TB_WORDS:
                if (el >= TD_WORDS_MS) { today_set_block(mt, TB_TEST, now_ms); break; }
                mt->t_cnt++;
                strcpy(mt->step_title, "WORDS & QSO");
                strcpy(mt->hint_line, "HOLD IT IN YOUR HEAD");
                if ((mt->t_cnt % 3u) != 1u || !build_phrase(mt))
                    build_varied_prompt(mt, (mt->t_cnt & 1u) ? TSRC_ABBREV : TSRC_WORDS, 3u);
                play_current_prompt(mt, false, now_ms);
                return;
            case TB_TEST:
                if (mt->t_cnt == 0u) {
                    mt->t_cnt = 1u;
                    strcpy(mt->step_title, "1-MIN SPEED TEST");
                    mt->prompt_len   = 0u;
                    mt->state        = MT_ST_STEP_DONE;
                    mt->state_end_ms = now_ms + 1800u;
                    mt->dirty        = true;
                    return;
                }
                if (mt->t_cnt == 1u) mt->t_block_ms = now_ms;
                else if (el >= TD_TEST_MS) { today_finish(mt, now_ms); return; }
                mt->t_cnt++;
                sprintf(mt->step_title, "SPEED TEST %uS",
                        (unsigned)((TD_TEST_MS - (now_ms - mt->t_block_ms)) / 1000u));
                strcpy(mt->hint_line, "ONE TRY EACH");
                build_varied_prompt(mt, TSRC_RANDOM,
                                    (mt->lesson < 5u) ? 1u : (uint8_t)(2u + (mt->t_cnt & 1u)));
                play_current_prompt(mt, false, now_ms);
                return;
            default: /* TB_DONE: skip/resume on the summary starts nothing new */
                mt->state = MT_ST_SUMMARY;
                mt->dirty = true;
                return;
        }
    }
}

/* ---- Guided Course VM Step Setup ---------------------------------------- */
static void guided_enter_step(mtrain_t *mt, uint8_t step, uint32_t now_ms);

static void prepare_next_prompt(mtrain_t *mt, uint32_t now_ms)
{
    clear_answer(mt);
    mt->attempt      = 0u;
    mt->wdbl_pass    = 0u;
    mt->sight_drill  = false;
    mt->reveal_prompt = false;
    mt->choice       = false;
    mt->rt_ms        = 0u;
    mt->rt_armed     = true;

    if (mt->mode == MT_MODE_TODAY) {
        today_next(mt, now_ms);
        return;
    }

    /* Check session timer limit (standalone modes) */
    if (!mt->guided && gCwCfg.train.session_min > 0u &&
        (mt->mode == MT_MODE_ECHO || mt->mode == MT_MODE_KOCH_ECHO ||
         mt->mode == MT_MODE_GEN  || mt->mode == MT_MODE_KOCH_GEN))
    {
        if ((now_ms - mt->sess_start_ms) >= (uint32_t)gCwCfg.train.session_min * 60000u) {
            mt->state = MT_ST_SUMMARY;
            strcpy(mt->step_title, "SESSION COMPLETE");
            MT_ComputeRecommendation(mt);
            (void)CW_StoreSaveProgress();
            mt->dirty = true;
            return;
        }
    }

    /* Check Max Words limit (Generator / Echo) */
    if (!mt->guided && gCwCfg.train.max_words > 0u && !gCwCfg.train.auto_stop &&
        (mt->mode == MT_MODE_GEN || mt->mode == MT_MODE_KOCH_GEN ||
         mt->mode == MT_MODE_ECHO || mt->mode == MT_MODE_KOCH_ECHO))
    {
        if (mt->gen_words_sent >= gCwCfg.train.max_words) {
            mt->state = MT_ST_SUMMARY;
            strcpy(mt->step_title, "SESSION COMPLETE");
            MT_ComputeRecommendation(mt);
            (void)CW_StoreSaveProgress();
            mt->dirty = true;
            return;
        }
    }

    if (mt->guided) {
        save_guided_checkpoint(mt);
        switch (mt->g_step) {
            case GS_INTRO: {
                if (mt->g_intro_idx >= mt->lesson) mt->g_intro_idx = (uint8_t)(mt->lesson - 1u);
                mt->prompt[0]     = mt->course_syms[mt->g_intro_idx];
                mt->prompt_len    = 1u;
                mt->reveal_prompt = true;
                sprintf(mt->step_title, "LEARN NEW (%u/%u)",
                        (unsigned)(mt->g_learn_streak), (unsigned)MT_LEARN_STREAK);
                strcpy(mt->hint_line, "KEY IT 3x IN A ROW");
                play_current_prompt(mt, mt->g_learn_streak == 0u, now_ms);
                return;
            }
            case GS_LISTEN:
                build_varied_prompt(mt, TSRC_RANDOM, 3u);
                sprintf(mt->step_title, "LISTEN (%u/4)", (unsigned)(mt->g_trial + 1u));
                strcpy(mt->hint_line, "HEAD COPY THEN CHECK");
                play_current_prompt(mt, false, now_ms);
                return;
            case GS_DRILL: {
                mt->sight_drill   = true;
                mt->reveal_prompt = true;
                const uint8_t pool = (mt->lesson < 3u) ? mt->lesson : 3u;
                const uint8_t sym  = mt->course_syms[mt->lesson - 1u - (mt->g_trial % pool)];
                mt->prompt_len     = 4u;
                for (uint8_t i = 0u; i < 4u; i++) mt->prompt[i] = sym;
                sprintf(mt->step_title, "SEND DRILL (%u/3)", (unsigned)(mt->g_trial + 1u));
                strcpy(mt->hint_line, "KEY WHAT YOU SEE");
                play_current_prompt(mt, false, now_ms);
                return;
            }
            case GS_ECHO_WARM: {
                const uint8_t gl = (mt->lesson >= 5u && (mt->g_trial & 1u)) ? 2u : 1u;
                build_varied_prompt(mt, TSRC_RANDOM, gl);
                sprintf(mt->step_title, "ECHO WARM (%u/8)", (unsigned)(mt->g_trial + 1u));
                strcpy(mt->hint_line, "LISTEN & KEY BACK");
                play_current_prompt(mt, false, now_ms);
                return;
            }
            case GS_WORDS_WARM: {
                /* Mix real English words & CW abbreviations so early lessons feel fun! */
                const uint8_t src = (mt->g_trial & 1u) ? TSRC_ABBREV : TSRC_WORDS;
                build_varied_prompt(mt, src, 2u);
                sprintf(mt->step_title, "WORD ECHO (%u/5)", (unsigned)(mt->g_trial + 1u));
                strcpy(mt->hint_line, "REAL WORD / ABBR!");
                play_current_prompt(mt, false, now_ms);
                return;
            }
            case GS_MASTER_CHAR: {
                /* Interleave adaptive chars with 2-char groups & real words/abbrevs (anti-boredom!) */
                const uint32_t roll = mt_rnd(mt, 10u);
                if ((++mt->t_cnt % 5u) == 0u) {
                    build_varied_prompt(mt, TSRC_RANDOM, 1u);
                    make_choice(mt);
                } else if (mt->lesson >= 5u && roll < 3u) {
                    build_varied_prompt(mt, (roll == 0u) ? TSRC_ABBREV : TSRC_WORDS, 2u);
                } else if (mt->lesson >= 4u && roll < 6u) {
                    build_varied_prompt(mt, TSRC_RANDOM, 2u);
                } else {
                    build_varied_prompt(mt, TSRC_RANDOM, 1u);
                }
                sprintf(mt->step_title, "MASTER L%u %u%%",
                        (unsigned)mt->lesson, (unsigned)MT_GetWindowPct());
                const uint8_t blk = MT_GetBlockingSym();
                if (blk) {
                    char lb[6];
                    MORSE_Label(blk, lb, sizeof(lb));
                    sprintf(mt->hint_line, "WORK ON %s TO PASS", lb);
                } else {
                    strcpy(mt->hint_line, "90% OF 50 TO UNLOCK");
                }
                play_current_prompt(mt, false, now_ms);
                return;
            }
            case GS_STAGE_GRP3:
                build_varied_prompt(mt, TSRC_RANDOM, 3u);
                sprintf(mt->step_title, "GROUPS 3 %u%%", (unsigned)MT_GetWindowPct());
                strcpy(mt->hint_line, "90% OF 50 TO PASS");
                play_current_prompt(mt, false, now_ms);
                return;
            case GS_STAGE_WORDS:
                build_varied_prompt(mt, TSRC_WORDS, 0u);
                sprintf(mt->step_title, "WORDS %u%%", (unsigned)MT_GetWindowPct());
                strcpy(mt->hint_line, "90% OF 50 TO PASS");
                play_current_prompt(mt, false, now_ms);
                return;
            case GS_STAGE_ABBR:
                build_varied_prompt(mt, TSRC_ABBREV, 0u);
                sprintf(mt->step_title, "ABBREVS %u%%", (unsigned)MT_GetWindowPct());
                strcpy(mt->hint_line, "90% OF 50 TO PASS");
                play_current_prompt(mt, false, now_ms);
                return;
            case GS_STAGE_CALLS:
                build_varied_prompt(mt, TSRC_CALLS, 0u);
                sprintf(mt->step_title, "CALLSIGNS %u%%", (unsigned)MT_GetWindowPct());
                strcpy(mt->hint_line, "90% OF 50 TO PASS");
                play_current_prompt(mt, false, now_ms);
                return;
            default: /* GS_STAGE_MIXED */
                build_varied_prompt(mt, TSRC_MIXED, 0u);
                strcpy(mt->step_title, "MASTERY MIXED");
                strcpy(mt->hint_line,  "FULL SPEED PRACTICE");
                play_current_prompt(mt, false, now_ms);
                return;
        }
    }

    /* Non-guided modes */
    if (mt->mode == MT_MODE_KOCH_LEARN) {
        mt->prompt[0]     = mt->newest_sym;
        mt->prompt_len    = 1u;
        mt->reveal_prompt = true;
        sprintf(mt->step_title, "LEARN L%u (%u/%u)",
                (unsigned)mt->lesson, (unsigned)mt->g_learn_streak, (unsigned)MT_LEARN_STREAK);
        strcpy(mt->hint_line, "ECHO 3x TO MASTER");
        play_current_prompt(mt, mt->g_learn_streak == 0u, now_ms);
    } else if (mt->mode == MT_MODE_KOCH_PREVIEW) {
        if (mt->preview_idx >= mt->course_len) mt->preview_idx = 0u;
        mt->prompt[0]     = mt->course_syms[mt->preview_idx];
        mt->prompt_len    = 1u;
        mt->reveal_prompt = true;
        sprintf(mt->step_title, "PREVIEW %u/%u",
                (unsigned)(mt->preview_idx + 1u), (unsigned)mt->course_len);
        strcpy(mt->hint_line, "U/D:CHAR  KEY:ECHO");
        play_current_prompt(mt, false, now_ms);
    } else if (mt->mode == MT_MODE_GEN || mt->mode == MT_MODE_KOCH_GEN) {
        build_varied_prompt(mt, gCwCfg.train.source, 0u);
        mt->reveal_prompt = (gCwCfg.train.gen_display == GDISP_CHAR);
        mt->gen_words_sent++;
        play_current_prompt(mt, false, now_ms);
    } else if (mt->mode == MT_MODE_ECHO || mt->mode == MT_MODE_KOCH_ECHO) {
        static const char *const kSrcTag[TSRC_COUNT] = {
            "RND", "ABBR", "WRD", "CALL", "PFX", "MIX", "FILE", "WEAK"
        };
        if (mt->koch_active)
            sprintf(mt->step_title, "KOCH L%02u %s", (unsigned)mt->lesson,
                    kSrcTag[gCwCfg.train.source % TSRC_COUNT]);
        else
            sprintf(mt->step_title, "ECHO %s", kSrcTag[gCwCfg.train.source % TSRC_COUNT]);
        build_varied_prompt(mt, gCwCfg.train.source, 0u);
        mt->reveal_prompt = (gCwCfg.train.echo_prompt != EPROMPT_SOUND);
        mt->gen_words_sent++;
        play_current_prompt(mt, false, now_ms);
    }
}

static bool lesson_has_words_or_abbrevs(mtrain_t *mt)
{
    const uint64_t mask = lesson_symbol_mask(mt);
    uint32_t probe = mt->rng ^ 0x13579BDFu;
    char tmp[16];
    if (CW_CorporaPickWord(mask, 2u, 10u, &probe, tmp, sizeof(tmp)) > 0u) return true;
    if (CW_CorporaPickAbbrev(mask, 2u, 10u, &probe, tmp, sizeof(tmp)) > 0u) return true;
    return false;
}

static void guided_enter_step(mtrain_t *mt, uint8_t step, uint32_t now_ms)
{
    const uint8_t c = (gCwCfg.train.course < CW_COURSE_COUNT) ? gCwCfg.train.course : 0u;

    /* Skip already completed one-time & alphabet steps */
    if (step == GS_PADDLE && (gCwProg.once & CW_ONCE_PADDLE))
        step = GS_EXPLORE;
    if (step == GS_EXPLORE && (gCwProg.once & CW_ONCE_EXPLORE))
        step = GS_INTRO;
    if (step == GS_WORDS_WARM && !lesson_has_words_or_abbrevs(mt))
        step = GS_MASTER_CHAR;
    if (step >= GS_INTRO && step <= GS_MASTER_CHAR && mt->lesson >= mt->lesson_max &&
        gCwProg.stage[c] > 0u)
    {
        step = (uint8_t)(GS_STAGE_GRP3 + gCwProg.stage[c] - 1u);
        if (step > GS_STAGE_MIXED) step = GS_STAGE_MIXED;
    }

    mt->g_step  = step;
    mt->g_trial = 0u;
    mt->dirty   = true;
    save_guided_checkpoint(mt);

    if (step == GS_PADDLE) {
        mt->pchk_stage = MT_PCHK_DIT;
        strcpy(mt->step_title, "1. PADDLE CHECK");
        strcpy(mt->hint_line,  "TAP LEFT PADDLE (DIT)");
        mt->state = MT_ST_THINK;
        return;
    }
    if (step == GS_EXPLORE) {
        mt->g_explore_mask = 0u;
        mt->free_len       = 0u;
        mt->free_buf[0]    = '\0';
        clear_answer(mt);
        strcpy(mt->step_title, "2. TRY KEYER");
        strcpy(mt->hint_line,  "HOLD DIT (LEFT)...");
        mt->state = MT_ST_THINK;
        return;
    }
    if (step == GS_INTRO) {
        const uint8_t prev = CW_CorporaPrevStop(mt->lesson, mt->lesson_min, mt->stop_mask);
        mt->g_intro_idx    = (mt->lesson > mt->lesson_min) ? prev : 0u;
        mt->g_learn_streak = 0u;
        save_guided_checkpoint(mt);
        prepare_next_prompt(mt, now_ms);
        return;
    }
    if (step == GS_STAGE_SPEED) {
        if (gCwCfg.train.pace_wpm < gCwCfg.train.listen_wpm) {
            gCwCfg.train.pace_wpm++;
            mt->sess_pace_wpm = gCwCfg.train.pace_wpm;
            gCwProg.stage[c]  = 1u;
            gCwProg.guided_step[c] = GS_STAGE_GRP3;
            clear_mastery_windows();
            (void)CW_StoreSaveSettings();
            (void)CW_StoreSaveProgress();
            sprintf(mt->step_title, "PACE UP -> %u WPM!", (unsigned)mt->sess_pace_wpm);
            strcpy(mt->hint_line, "GREAT PROGRESS!");
            mt->state        = MT_ST_STEP_DONE;
            mt->state_end_ms = now_ms + 1800u;
            if (gCwCfg.train.confirm_tone) MPLAY_ChimeLevelUp(&mt->player, now_ms);
            return;
        }
        step = GS_STAGE_MIXED;
        mt->g_step = step;
        save_guided_checkpoint(mt);
    }

    prepare_next_prompt(mt, now_ms);
}

static void guided_advance(mtrain_t *mt, uint32_t now_ms)
{
    const uint8_t c = (gCwCfg.train.course < CW_COURSE_COUNT) ? gCwCfg.train.course : 0u;
    switch (mt->g_step) {
        case GS_PADDLE:
            gCwProg.once |= CW_ONCE_PADDLE;
            (void)CW_StoreSaveProgress();
            guided_enter_step(mt, GS_EXPLORE, now_ms);
            break;
        case GS_EXPLORE:
            gCwProg.once |= CW_ONCE_EXPLORE;
            (void)CW_StoreSaveProgress();
            guided_enter_step(mt, GS_INTRO, now_ms);
            break;
        case GS_INTRO:
            if (mt->g_intro_idx + 1u < mt->lesson) {
                mt->g_intro_idx++;
                mt->g_learn_streak = 0u;
                save_guided_checkpoint(mt);
                (void)CW_StoreSaveProgress();
                prepare_next_prompt(mt, now_ms);
            } else {
                guided_enter_step(mt, GS_LISTEN, now_ms);
                (void)CW_StoreSaveProgress();
            }
            break;
        case GS_LISTEN:
            if (++mt->g_trial < 4u) prepare_next_prompt(mt, now_ms);
            else { guided_enter_step(mt, GS_DRILL, now_ms); (void)CW_StoreSaveProgress(); }
            break;
        case GS_DRILL:
            if (++mt->g_trial < 3u) prepare_next_prompt(mt, now_ms);
            else { guided_enter_step(mt, GS_ECHO_WARM, now_ms); (void)CW_StoreSaveProgress(); }
            break;
        case GS_ECHO_WARM:
            if (++mt->g_trial < 8u) prepare_next_prompt(mt, now_ms);
            else { guided_enter_step(mt, GS_WORDS_WARM, now_ms); (void)CW_StoreSaveProgress(); }
            break;
        case GS_WORDS_WARM:
            if (++mt->g_trial < 5u) prepare_next_prompt(mt, now_ms);
            else { guided_enter_step(mt, GS_MASTER_CHAR, now_ms); (void)CW_StoreSaveProgress(); }
            break;
        case GS_MASTER_CHAR:
            if (MT_IsPassing(true)) {
                if (mt->lesson < mt->lesson_max) {
                    MT_UnlockNextLesson();
                    load_active_course(mt);
                    mt->g_step      = GS_INTRO;
                    mt->g_trial     = 0u;
                    const uint8_t prev = CW_CorporaPrevStop(mt->lesson, mt->lesson_min, mt->stop_mask);
                    mt->g_intro_idx = (mt->lesson > mt->lesson_min) ? prev : 0u;
                    save_guided_checkpoint(mt);
                    (void)CW_StoreSaveProgress();
                    sprintf(mt->step_title, "LEVEL UP! L%u", (unsigned)mt->lesson);
                    MT_ComputeRecommendation(mt);
                    mt->state = MT_ST_SUMMARY;
                    mt->dirty = true;
                    if (gCwCfg.train.confirm_tone) MPLAY_ChimeLevelUp(&mt->player, now_ms);
                } else {
                    clear_mastery_windows();
                    gCwProg.stage[c]       = 1u;
                    gCwProg.guided_step[c] = GS_STAGE_GRP3;
                    mt->g_step             = GS_STAGE_GRP3;
                    (void)CW_StoreSaveProgress();
                    strcpy(mt->step_title, "ALL CHARS MASTERED!");
                    MT_ComputeRecommendation(mt);
                    mt->state = MT_ST_SUMMARY;
                    mt->dirty = true;
                    if (gCwCfg.train.confirm_tone) MPLAY_ChimeLevelUp(&mt->player, now_ms);
                }
            } else {
                prepare_next_prompt(mt, now_ms);
            }
            break;
        case GS_STAGE_GRP3:
        case GS_STAGE_WORDS:
        case GS_STAGE_ABBR:
        case GS_STAGE_CALLS:
            if (MT_IsPassing(false)) {
                clear_mastery_windows();
                gCwProg.stage[c]       = (uint8_t)(mt->g_step - GS_STAGE_GRP3 + 2u);
                mt->g_step             = (uint8_t)(mt->g_step + 1u);
                save_guided_checkpoint(mt);
                (void)CW_StoreSaveProgress();
                strcpy(mt->step_title, "STAGE PASSED!");
                MT_ComputeRecommendation(mt);
                mt->state = MT_ST_SUMMARY;
                mt->dirty = true;
                if (gCwCfg.train.confirm_tone) MPLAY_ChimeLevelUp(&mt->player, now_ms);
            } else {
                prepare_next_prompt(mt, now_ms);
            }
            break;
        default:
            prepare_next_prompt(mt, now_ms);
            break;
    }
}

/* ---- Evaluate Operator Echo Answer -------------------------------------- */
static void restore_capped_wpm(mtrain_t *mt)
{
    if (mt->key_wpm_capped) {
        mt->sess_key_wpm   = mt->saved_key_wpm;
        mt->key_wpm_capped = false;
        cwk_cfg_t kc = gCwCfg.keyer;
        kc.wpm = mt->sess_key_wpm;
        CWK_ApplyCfg(&mt->keyer, &kc);
    }
}

/* Today keeps moving: one retry, none in the speed test */
static uint8_t max_retries(const mtrain_t *mt)
{
    const uint8_t pref = gCwCfg.train.echo_retries;
    if (mt->mode != MT_MODE_TODAY) return pref;
    if (mt->t_block == TB_TEST)    return 0u;
    return pref ? 1u : 0u;
}

/* Nobody is answering: stop and wait instead of scoring the empty room as mistakes.
 * Touching the paddle, MENU or * goes on with the same prompt. */
static bool pause_if_away(mtrain_t *mt, uint32_t now_ms)
{
    if (!auto_pauses(mt) || mt->t_timeouts < MT_AWAY_TIMEOUTS)
        return false;
    mt->t_timeouts = 0u;
    clear_answer(mt);
    MPLAY_Stop(&mt->player);
    CWK_Reset(&mt->keyer);
    mt->resume_state = MT_ST_PLAY;
    mt->state        = MT_ST_PAUSED;
    begin_pause(mt, now_ms);
    (void)CW_StoreSaveProgress();
    mt->dirty = true;
    return true;
}

static void evaluate_answer(mtrain_t *mt, bool is_timeout, uint32_t now_ms)
{
    restore_capped_wpm(mt);
    if (!is_timeout)                 mt->t_timeouts = 0u;
    else if (mt->t_timeouts < 255u)  mt->t_timeouts++;

    /* Flush any partial symbol (including <ERR> 7+ dits delete-all!) */
    if (mt->cur_depth > 0u) {
        const bool is_err = (mt->cur_depth >= 7u && mt->cur_dahs == 0u);
        const uint8_t sym = (!is_err && mt->cur_depth <= MORSE_ELEMENTS_MAX)
                          ? MORSE_Decode(mt->cur_code) : 0u;
        mt->cur_code   = 1u;
        mt->cur_depth  = 0u;
        mt->cur_dahs   = 0u;
        mt->cur_pat[0] = '\0';
        if (is_err) {
            clear_answer(mt);
            mt->erase_flash_until_ms = now_ms + 900u;
            mt->state        = MT_ST_THINK;
            mt->state_end_ms = now_ms + (uint32_t)gCwCfg.train.echo_think_s * 1000u;
            mt->dirty        = true;
            return;
        }
        if (sym != 0u && mt->answer_len < MT_ANSWER_MAX)
            mt->answer[mt->answer_len++] = sym;
    }

    /* Special: Koch Learn / Preview silent timeout just repeats cleanly */
    if (is_timeout && (mt->mode == MT_MODE_KOCH_PREVIEW || MT_IsIntro(mt)))
    {
        if (pause_if_away(mt, now_ms)) return;
        clear_answer(mt);
        play_current_prompt(mt, false, now_ms);
        return;
    }

    bool right = false;
    if (!is_timeout) {
        uint8_t  exp[MT_PROMPT_MAX], map[MT_PROMPT_MAX];
        uint16_t wm = 0u;
        const uint8_t elen = compact_prompt(mt, exp, map);
        const uint8_t d = levenshtein_grade(exp, elen, mt->answer, mt->answer_len,
                                            &wm, &mt->exp_sym, &mt->got_sym);
        mt->wrong_mask = 0u;
        for (uint8_t i = 0u; i < elen; i++)
            if ((wm >> i) & 1u) mt->wrong_mask |= (uint16_t)(1u << map[i]);
        if (d == 0u) {
            right = true;
        } else if (!mt->choice && try_join_answer(mt, exp, elen)) {
            right          = true;
            mt->wrong_mask = 0u;
        }
    } else {
        mt->wrong_mask = (uint16_t)((1u << mt->prompt_len) - 1u);
        mt->exp_sym    = mt->prompt_len ? mt->prompt[0] : 0u;
        mt->got_sym    = 0u;
    }

    mt->verdict = right ? MT_VERDICT_RIGHT : (is_timeout ? MT_VERDICT_TIMEOUT : MT_VERDICT_WRONG);

    /* Learn / Preview streak tracking */
    if (MT_IsIntro(mt)) {
        if (right) mt->g_learn_streak++;
        else       mt->g_learn_streak = 0u;
    } else if (mt->mode != MT_MODE_KOCH_PREVIEW) {
        if (right && mt->attempt == 0u && mt->mode == MT_MODE_TODAY && mt->t_block == TB_MIX)
            mt->t_ok++;
        record_first_try_stats(mt, right, is_timeout);
        update_weights_on_result(mt, right);

        /* Morserino-32 / Alt2 Adaptive Speed (standalone Echo only) */
        if (!auto_pauses(mt) && gCwCfg.train.adapt_speed) {
            const uint8_t base = gCwCfg.train.listen_wpm;
            const uint8_t lo   = (base > 15u) ? (uint8_t)(base - 10u) : 5u;
            const uint8_t hi   = (base < 50u) ? (uint8_t)(base + 10u) : 60u;
            if (right && mt->sess_listen_wpm < hi)      mt->sess_listen_wpm++;
            else if (!right && mt->sess_listen_wpm > lo) mt->sess_listen_wpm--;
        }
    }

    /* Reveal prompt if right OR retries exhausted */
    const uint8_t max_ret = max_retries(mt);
    const bool exhausted = (!right && max_ret < 7u && mt->attempt >= max_ret);
    if (right || exhausted)
        mt->reveal_prompt = true;

    if (gCwCfg.train.confirm_tone) {
        if (right) MPLAY_ChimeOk(&mt->player, now_ms);
        else       MPLAY_ChimeErr(&mt->player, now_ms);
    }

    mt->state        = MT_ST_FEEDBACK;
    const bool quick = (mt->mode == MT_MODE_TODAY && mt->t_block == TB_TEST);
    mt->state_end_ms = now_ms + (quick ? 350u : (right ? (mt->joined_hint ? 1500u : 850u) : 1350u));
    mt->dirty        = true;
}

/* ---- Commit Keyed Symbol from Keyer into Trainer ------------------------ */
static void free_append_sym(mtrain_t *mt, uint8_t sym)
{
    if (sym == MORSE_ERASE) {
        while (mt->free_len > 0u && mt->free_buf[mt->free_len - 1u] == ' ')
            mt->free_len--;
        while (mt->free_len > 0u && mt->free_buf[mt->free_len - 1u] != ' ')
            mt->free_len--;
        mt->free_buf[mt->free_len] = '\0';
        mt->dirty = true;
        return;
    }
    if (sym == ' ') {
        if (mt->free_len == 0u || mt->free_buf[mt->free_len - 1u] == ' ')
            return;
        if (mt->free_len >= MT_FREE_MAX) {
            memmove(mt->free_buf, mt->free_buf + 16u, MT_FREE_MAX - 16u);
            mt->free_len = MT_FREE_MAX - 16u;
        }
        mt->free_buf[mt->free_len++] = ' ';
        mt->free_buf[mt->free_len]   = '\0';
        mt->dirty = true;
        return;
    }
    char lbl[6];
    const uint8_t n = MORSE_Label(sym, lbl, sizeof(lbl));
    for (uint8_t i = 0u; i < n; i++) {
        if (mt->free_len >= MT_FREE_MAX) {
            memmove(mt->free_buf, mt->free_buf + 16u, MT_FREE_MAX - 16u);
            mt->free_len = MT_FREE_MAX - 16u;
        }
        mt->free_buf[mt->free_len++] = lbl[i];
    }
    mt->free_buf[mt->free_len] = '\0';
    mt->dirty = true;
}

static void on_keyer_elem(mtrain_t *mt, bool is_dah, uint16_t mark_ms, uint32_t now_ms)
{
    mt->erase_flash_until_ms = 0u;
    mt->choice = false; /* keyed instead of picking a number */
    if (mt->state == MT_ST_THINK) {
        mt->state      = MT_ST_ANSWER;
        mt->answer_len = 0u;
    }

    /* True silence gap = element start (now - mark) minus previous element end */
    const uint32_t elem_start_ms = (now_ms >= mark_ms) ? (now_ms - mark_ms) : 0u;
    const uint32_t gap = (mt->last_elem_up_ms > 0u && elem_start_ms > mt->last_elem_up_ms)
                       ? (elem_start_ms - mt->last_elem_up_ms) : 0u;

    /* Update intra-letter gap estimate if not first element of symbol */
    if (mt->cur_depth > 0u && mt->last_elem_up_ms > 0u) {
        const uint32_t dit = CWK_DitMs(mt->sess_key_wpm);
        uint32_t g16 = (gap * 16u) / (dit ? dit : 60u);
        if (g16 >= 8u && g16 <= 48u)
            mt->space16 = (uint16_t)((3u * mt->space16 + g16) / 4u);
    } else if (mt->answer_len > 0u && mt->last_elem_up_ms > 0u) {
        /* Record inter-letter gap for split-letter joining */
        const uint32_t g8  = gap / 8u;
        mt->gap8[mt->answer_len] = (uint16_t)((g8 > 65535u) ? 65535u : g8);
        const uint32_t dit = CWK_DitMs(mt->sess_key_wpm);
        uint32_t g16 = (gap * 16u) / (dit ? dit : 60u);
        if (g16 >= 32u && g16 <= 112u)
            mt->char16 = (uint16_t)((3u * mt->char16 + g16) / 4u);
    }

    mt->last_elem_up_ms = now_ms;

    if (is_dah && mt->cur_dahs < 255u)
        mt->cur_dahs++;
    if (mt->cur_depth < MORSE_ELEMENTS_MAX) {
        mt->cur_pat[mt->cur_depth]      = is_dah ? '-' : '.';
        mt->cur_pat[mt->cur_depth + 1u] = '\0';
        mt->cur_code = (uint8_t)((mt->cur_code << 1) | (is_dah ? 1u : 0u));
    }
    if (mt->cur_depth < 255u)
        mt->cur_depth++;
    if (mt->cur_dahs == 0u) {
        if (mt->cur_depth >= 10u && (mt->mode == MT_MODE_FREE || (mt->guided && mt->g_step == GS_EXPLORE)))
            strcpy(mt->cur_pat, "<CLR>");
        else if (mt->cur_depth >= 7u)
            strcpy(mt->cur_pat, "<ERR>");
    }
    mt->dirty = true;
}

static void commit_keyed_sym(mtrain_t *mt, uint32_t now_ms)
{
    if (mt->cur_depth == 0u)
        return;

    const uint8_t n    = mt->cur_depth;
    const uint8_t dahs = mt->cur_dahs;
    /* Alt2 <ERR> / <HH>: >= 7 consecutive dits deletes answer / last word; >= 10 wipes free screen */
    const bool is_err      = (n >= 7u && dahs == 0u);
    const bool is_wipe_all = (n >= 10u && dahs == 0u);
    const uint8_t sym      = is_err ? MORSE_ERASE
                                    : ((n <= MORSE_ELEMENTS_MAX) ? MORSE_Decode(mt->cur_code) : 0u);

    mt->cur_code   = 1u;
    mt->cur_depth  = 0u;
    mt->cur_dahs   = 0u;
    mt->cur_pat[0] = '\0';

    if (mt->mode == MT_MODE_FREE) {
        if (is_wipe_all) MT_ActionFreeClear(mt);
        else             free_append_sym(mt, sym ? sym : (uint8_t)'?');
        return;
    }

    if (mt->guided && mt->g_step == GS_EXPLORE) {
        /* Alt2 proven Explore Keying: hold DITs (2+ dits), hold DAHs (2+ dahs), and mix/squeeze! */
        const uint8_t min_run = (gCwCfg.keyer.mode == CWK_STRAIGHT) ? 1u : 2u;
        if (n >= min_run && dahs == 0u)            mt->g_explore_mask |= 1u;
        else if (n >= min_run && dahs == n)        mt->g_explore_mask |= 2u;
        else if (n >= 2u && dahs > 0u && dahs < n) mt->g_explore_mask |= 4u;

        if (is_wipe_all) MT_ActionFreeClear(mt);
        else             free_append_sym(mt, sym ? sym : (uint8_t)'?');

        if (mt->g_explore_mask == 7u) {
            strcpy(mt->step_title, "KEYING READY!");
            strcpy(mt->hint_line,  "STARTING LESSON...");
            mt->state        = MT_ST_STEP_DONE;
            mt->state_end_ms = now_ms + 1100u;
            if (gCwCfg.train.confirm_tone) MPLAY_ChimeOk(&mt->player, now_ms);
        } else if ((mt->g_explore_mask & 1u) == 0u) {
            strcpy(mt->hint_line, "HOLD DIT (LEFT)...");
        } else if ((mt->g_explore_mask & 2u) == 0u) {
            strcpy(mt->hint_line, "HOLD DAH (RIGHT)...");
        } else {
            strcpy(mt->hint_line, "SQUEEZE BOTH LEVERS");
        }
        mt->dirty = true;
        return;
    }

    /* Echo / Learn / Preview: 7+ consecutive dits (<ERR>/<HH>) deletes ALL keyed chars! */
    if (is_err) {
        clear_answer(mt);
        mt->erase_flash_until_ms = now_ms + 900u;
        mt->state        = MT_ST_THINK;
        mt->state_end_ms = now_ms + (uint32_t)gCwCfg.train.echo_think_s * 1000u;
        mt->dirty        = true;
        return;
    }

    if (sym == 'E') {
        mt->e_streak++;
        /* Morserino-32: 4 consecutive 'E's resets answer unless prompt starts with E */
        if (mt->e_streak >= 4u && (mt->prompt_len == 0u || mt->prompt[0] != 'E')) {
            clear_answer(mt);
            mt->erase_flash_until_ms = now_ms + 900u;
            mt->state        = MT_ST_THINK;
            mt->state_end_ms = now_ms + (uint32_t)gCwCfg.train.echo_think_s * 1000u;
            mt->dirty        = true;
            return;
        }
    } else {
        mt->e_streak = 0u;
    }

    if (mt->answer_len < MT_ANSWER_MAX)
        mt->answer[mt->answer_len++] = sym ? sym : (uint8_t)'?';
    mt->dirty = true;
}

/* ---- Public Lifecycle & Step -------------------------------------------- */
void MT_Start(mtrain_t *mt, mt_mode_t mode, uint32_t seed, uint32_t now_ms)
{
    memset(mt, 0, sizeof(*mt));
    MPLAY_Init(&mt->player);

    mt->mode            = mode;
    mt->cur_code        = 1u;
    mt->rng             = seed ? seed : 0xC0DEC0DEu;
    mt->sess_start_ms   = now_ms;
    mt->sess_listen_wpm = gCwCfg.train.listen_wpm;
    mt->sess_pace_wpm   = gCwCfg.train.pace_wpm;
    mt->sess_key_wpm    = gCwCfg.train.key_wpm;
    mt->space16         = 16u; /* 1.0 dit */
    mt->char16          = 48u; /* 3.0 dits */
    mt->sk_dit_ms       = CWK_DitMs(mt->sess_key_wpm);
    mt->sk_dah_ms       = (uint16_t)(mt->sk_dit_ms * 3u);
    mt->guided          = (mode == MT_MODE_GUIDED);
    mt->koch_active     = (mode == MT_MODE_GUIDED || mode == MT_MODE_KOCH_LEARN ||
                           mode == MT_MODE_KOCH_PREVIEW || mode == MT_MODE_KOCH_GEN ||
                           mode == MT_MODE_KOCH_ECHO || mode == MT_MODE_TODAY);
    mt->adaptive_draw   = mt->guided || mode == MT_MODE_TODAY ||
                          (mode == MT_MODE_KOCH_ECHO && gCwCfg.train.weak_boost > 0u);

    cwk_cfg_t kc = gCwCfg.keyer;
    kc.wpm = mt->sess_key_wpm;
    CWK_Init(&mt->keyer, &kc);

    gCwFileBusy = false; /* an upload that never finished must not block the File Player */
    load_active_course(mt);
    gCwProg.total_sessions++;
    mt->preview_idx = (mt->lesson > 0u) ? (uint8_t)(mt->lesson - 1u) : 0u;
    mt->dirty       = true;

    if (mode == MT_MODE_PADDLE) {
        mt->pchk_stage = MT_PCHK_DIT;
        strcpy(mt->step_title, "PADDLE CHECK");
        strcpy(mt->hint_line,  "TAP LEFT PADDLE (DIT)");
        mt->state = MT_ST_THINK;
    } else if (mode == MT_MODE_FREE) {
        strcpy(mt->step_title, "FREE KEYER (NO RF)");
        strcpy(mt->hint_line,  "1-8:MEM  *:CLR  E:END");
        mt->state = MT_ST_ANSWER;
    } else if (mode == MT_MODE_GUIDED) {
        /* Resume right where the learner left off across restarts / interruptions! */
        const uint8_t c = (gCwCfg.train.course < CW_COURSE_COUNT) ? gCwCfg.train.course : 0u;
        const uint8_t saved_step = gCwProg.guided_step[c];
        if (saved_step >= GS_INTRO && saved_step <= GS_STAGE_MIXED &&
            (gCwProg.once & CW_ONCE_PADDLE) && (gCwProg.once & CW_ONCE_EXPLORE))
        {
            const uint8_t saved_trial = gCwProg.guided_trial[c];
            const uint8_t saved_intro = gCwProg.guided_intro_idx[c];
            guided_enter_step(mt, saved_step, now_ms);
            if (mt->g_step == saved_step) {
                mt->g_trial = saved_trial;
                if (saved_step == GS_INTRO && saved_intro < mt->lesson)
                    mt->g_intro_idx = saved_intro;
                if (mt->state == MT_ST_PLAY)
                    prepare_next_prompt(mt, now_ms);
            }
        } else {
            guided_enter_step(mt, GS_PADDLE, now_ms);
        }
    } else if (mode == MT_MODE_KOCH_LEARN || mode == MT_MODE_KOCH_PREVIEW) {
        prepare_next_prompt(mt, now_ms);
    } else if (mode == MT_MODE_TODAY) {
        today_begin(mt, now_ms);
    } else {
        /* Generator & Echo start Armed (Morserino-32 UX: paddle or MENU starts) */
        mt->need_preamble = true;
        mt->state         = MT_ST_ARMED;
        strcpy(mt->step_title, (mode == MT_MODE_GEN || mode == MT_MODE_KOCH_GEN)
                                ? "CW GENERATOR READY" : "ECHO TRAINER READY");
        strcpy(mt->hint_line, "TAP PADDLE OR MENU");
    }
}

void MT_Stop(mtrain_t *mt, uint32_t now_ms)
{
    restore_capped_wpm(mt);
    MPLAY_Stop(&mt->player);
    CWK_Reset(&mt->keyer);

    /* Persist Guided Course checkpoint, adaptive weights & practice minutes cleanly on exit */
    save_guided_checkpoint(mt);
    if (mt->koch_active && mt->adaptive_draw) {
        for (uint8_t k = 0u; k < mt->lesson && k < mt->course_len; k++) {
            const int8_t si = MORSE_Index(mt->course_syms[k]);
            if (si >= 0 && mt->weight[k] > 0u)
                gCwProg.sym_weight[si] = mt->weight[k];
        }
    }
    gCwProg.last_mode = (uint8_t)mt->mode;
    const uint32_t elapsed_s = (now_ms - mt->sess_start_ms) / 1000u;
    if (elapsed_s >= 30u) {
        uint16_t mins = (uint16_t)((elapsed_s + 30u) / 60u);
        if (gCwProg.total_minutes + mins < 65000u)
            gCwProg.total_minutes += mins;
    }
    today_count_session(mt);
    (void)CW_StoreSaveProgress();
    (void)CW_StoreSaveLearn();
    if (mt->pace_dirty) {
        mt->pace_dirty = false;
        (void)CW_StoreSaveSettings();
    }
    mt->state = MT_ST_IDLE;
}

static uint16_t step_paddle_check(mtrain_t *mt, bool left, bool right, uint32_t now_ms)
{
    const bool dit = gCwCfg.keyer.swap ? right : left;
    const bool dah = gCwCfg.keyer.swap ? left  : right;

    switch (mt->pchk_stage) {
        case MT_PCHK_DIT:
            if (dit && !dah) {
                mt->pchk_stage = MT_PCHK_DAH;
                strcpy(mt->hint_line, "NOW TAP RIGHT (DAH)");
                mt->dirty = true;
            } else if (dah && !dit) {
                mt->pchk_stage = MT_PCHK_SWAP_OFFER;
                strcpy(mt->hint_line, "REVERSED? MENU:SWAP");
                mt->dirty = true;
            }
            break;
        case MT_PCHK_SWAP_OFFER:
            if (dit && !dah) {
                mt->pchk_stage = MT_PCHK_DAH;
                strcpy(mt->hint_line, "NOW TAP RIGHT (DAH)");
                mt->dirty = true;
            }
            break;
        case MT_PCHK_DAH:
            if (dah && !dit) {
                mt->pchk_stage = MT_PCHK_SQUEEZE;
                strcpy(mt->hint_line, "SQUEEZE BOTH LEVERS");
                mt->dirty = true;
            }
            break;
        case MT_PCHK_SQUEEZE:
            if (dit && dah) {
                mt->pchk_stage      = MT_PCHK_RELEASE;
                mt->pchk_release_ms = 0u;
                strcpy(mt->hint_line, "RELEASE BOTH LEVERS");
                mt->dirty = true;
            }
            break;
        case MT_PCHK_RELEASE:
            if (!dit && !dah) {
                if (mt->pchk_release_ms == 0u)
                    mt->pchk_release_ms = now_ms;
                else if ((now_ms - mt->pchk_release_ms) >= 60u) {
                    mt->pchk_stage = MT_PCHK_OK;
                    strcpy(mt->hint_line, "PADDLE OK!");
                    if (gCwCfg.train.confirm_tone)
                        MPLAY_ChimeOk(&mt->player, now_ms);
                    if (mt->guided) {
                        mt->state        = MT_ST_STEP_DONE;
                        mt->state_end_ms = now_ms + 1200u;
                    }
                    mt->dirty = true;
                }
            } else {
                mt->pchk_release_ms = 0u;
            }
            break;
        case MT_PCHK_OK:
            break;
    }

    const uint16_t chime = MPLAY_Step(&mt->player, now_ms);
    if (chime) return chime;
    if (dit) return gCwCfg.pitch_hz;
    if (dah) return MPLAY_ApplyToneShift(gCwCfg.pitch_hz, 1u);
    return 0u;
}

uint16_t MT_StepEx(mtrain_t *mt, bool left, bool right, bool ptt,
                   uint8_t closed_raw, uint32_t now_us, uint32_t now_ms)
{
    if (mt->state == MT_ST_PAUSED && !mt->paused_by_ui && auto_pauses(mt) && (left || right || ptt)) {
        MT_ActionStartOrPause(mt, now_ms);
        return 0u;
    }
    if (mt->state == MT_ST_IDLE || mt->state == MT_ST_PAUSED)
        return 0u;

    /* Summary screen: let Level-Up / OK chime finish cleanly, zero keying */
    if (mt->state == MT_ST_SUMMARY)
        return MPLAY_Step(&mt->player, now_ms);

    if (mt->erase_flash_until_ms != 0u && (int32_t)(now_ms - mt->erase_flash_until_ms) >= 0) {
        mt->erase_flash_until_ms = 0u;
        mt->dirty = true;
    }

    /* 1. Paddle Check activity */
    if (mt->mode == MT_MODE_PADDLE || (mt->guided && mt->g_step == GS_PADDLE && mt->state != MT_ST_STEP_DONE))
        return step_paddle_check(mt, left, right, now_ms);

    /* 2. Armed state: touching either paddle or PTT starts immediately! */
    if (mt->state == MT_ST_ARMED) {
        if (left || right || ptt) {
            prepare_next_prompt(mt, now_ms);
        }
        return 0u;
    }

    /* 3. Auto-Stop state (Morserino-32: Left/DIT = Repeat, Right/DAH = Next) */
    if (mt->state == MT_ST_AUTOSTOP) {
        const bool dit = gCwCfg.keyer.swap ? right : left;
        const bool dah = gCwCfg.keyer.swap ? left  : right;
        if (dit) {
            play_current_prompt(mt, false, now_ms);
        } else if (dah || ptt) {
            prepare_next_prompt(mt, now_ms);
        }
        return 0u;
    }

    /* 4. Step Done celebration transition */
    if (mt->state == MT_ST_STEP_DONE) {
        const uint16_t hz = MPLAY_Step(&mt->player, now_ms);
        if ((int32_t)(now_ms - mt->state_end_ms) >= 0 && !MPLAY_IsBusy(&mt->player)) {
            if (mt->guided) {
                if (mt->g_step == GS_MASTER_CHAR) {
                    const uint8_t c = (gCwCfg.train.course < CW_COURSE_COUNT) ? gCwCfg.train.course : 0u;
                    guided_enter_step(mt, gCwProg.stage[c] ? GS_STAGE_GRP3 : GS_INTRO, now_ms);
                } else if (mt->g_step >= GS_STAGE_GRP3 && mt->g_step <= GS_STAGE_CALLS) {
                    guided_enter_step(mt, (uint8_t)(mt->g_step + 1u), now_ms);
                } else if (mt->g_step == GS_STAGE_SPEED) {
                    guided_enter_step(mt, GS_STAGE_GRP3, now_ms);
                } else {
                    guided_advance(mt, now_ms);
                }
            } else if (mt->mode == MT_MODE_TODAY) {
                if (mt->t_block == TB_INTRO && mt->g_learn_streak >= MT_LEARN_STREAK) {
                    mt->g_intro_idx++;
                    mt->g_learn_streak = 0u;
                }
                prepare_next_prompt(mt, now_ms);
            } else if (mt->mode == MT_MODE_KOCH_LEARN) {
                /* Standalone Learn New Char done -> switch smoothly to Koch Echo! */
                mt->mode          = MT_MODE_KOCH_ECHO;
                mt->adaptive_draw = true;
                mt->need_preamble = false;
                prepare_next_prompt(mt, now_ms);
            }
        }
        return hz;
    }

    /* 5. Feedback state (OK / ERR chime + visual verdict) */
    if (mt->state == MT_ST_FEEDBACK) {
        const uint16_t hz = MPLAY_Step(&mt->player, now_ms);
        if ((int32_t)(now_ms - mt->state_end_ms) >= 0 && !MPLAY_IsBusy(&mt->player)) {
            if (mt->mode == MT_MODE_KOCH_PREVIEW) {
                clear_answer(mt);
                play_current_prompt(mt, false, now_ms);
            } else if (MT_IsIntro(mt)) {
                if (mt->g_learn_streak >= MT_LEARN_STREAK) {
                    strcpy(mt->step_title, "CHAR LEARNED!");
                    strcpy(mt->hint_line,  "WELL DONE!");
                    mt->state        = MT_ST_STEP_DONE;
                    mt->state_end_ms = now_ms + 1200u;
                    mt->dirty        = true;
                } else {
                    clear_answer(mt);
                    play_current_prompt(mt, false, now_ms);
                }
            } else if (mt->verdict == MT_VERDICT_RIGHT) {
                if (mt->guided) guided_advance(mt, now_ms);
                else            prepare_next_prompt(mt, now_ms);
            } else {
                if (mt->verdict == MT_VERDICT_TIMEOUT && pause_if_away(mt, now_ms))
                    return 0u;
                const uint8_t max_ret = max_retries(mt);
                if (max_ret == 7u || mt->attempt < max_ret) {
                    mt->attempt++;
                    clear_answer(mt);
                    play_current_prompt(mt, false, now_ms);
                } else {
                    if (mt->guided) guided_advance(mt, now_ms);
                    else            prepare_next_prompt(mt, now_ms);
                }
            }
        }
        return hz;
    }

    /* 6. Reveal pause (Generator word-by-word or Guided Listen) */
    if (mt->state == MT_ST_REVEAL) {
        /* Standalone Generator: touching paddle pauses */
        if (!mt->guided && (left || right)) {
            mt->resume_state = MT_ST_REVEAL;
            mt->state        = MT_ST_PAUSED;
            mt->dirty        = true;
            return 0u;
        }
        if ((int32_t)(now_ms - mt->state_end_ms) >= 0) {
            if (mt->guided) guided_advance(mt, now_ms);
            else            prepare_next_prompt(mt, now_ms);
        }
        return 0u;
    }

    /* 7. Playing prompt audio */
    if (mt->state == MT_ST_PLAY) {
        const uint16_t hz = MPLAY_Step(&mt->player, now_ms);
        if (mt->player.sym_just_started)
            mt->dirty = true;
        if (mt->player.finished_flag) {
            /* If we just played VVV <KA> preamble, now play actual prompt! */
            if (mt->prompt_len > 0u && mt->player.len == 5u &&
                mt->player.syms[0] == 'V' && mt->player.syms[4] == MORSE_KA)
            {
                play_current_prompt(mt, false, now_ms);
                return MPLAY_Step(&mt->player, now_ms);
            }

            const bool is_gen = (mt->mode == MT_MODE_GEN || mt->mode == MT_MODE_KOCH_GEN ||
                                 (mt->guided && mt->g_step == GS_LISTEN));
            if (is_gen) {
                /* Morserino-32 Each Word 2x */
                if (!mt->guided && gCwCfg.train.word_doubler != WDBL_OFF && mt->wdbl_pass == 0u) {
                    mt->wdbl_pass = 1u;
                    play_current_prompt(mt, false, now_ms);
                    return MPLAY_Step(&mt->player, now_ms);
                }
                mt->reveal_prompt = (mt->guided || gCwCfg.train.gen_display != GDISP_OFF);
                if (!mt->guided && gCwCfg.train.auto_stop) {
                    mt->state = MT_ST_AUTOSTOP;
                    strcpy(mt->hint_line, "DIT:REP  DAH:NEXT");
                } else {
                    mt->state        = MT_ST_REVEAL;
                    mt->state_end_ms = now_ms + (mt->guided ? (1000u + mt->player.played_ms / 4u)
                                                            : mt->player.word_gap_ms);
                }
                mt->dirty = true;
            } else {
                /* Echo / Learn / Preview: enter THINK wait for operator reply! */
                if (gCwCfg.train.echo_max_wpm > 0u && mt->sess_key_wpm > gCwCfg.train.echo_max_wpm) {
                    mt->saved_key_wpm  = mt->sess_key_wpm;
                    mt->sess_key_wpm   = gCwCfg.train.echo_max_wpm;
                    mt->key_wpm_capped = true;
                    cwk_cfg_t kc = gCwCfg.keyer;
                    kc.wpm = mt->sess_key_wpm;
                    CWK_ApplyCfg(&mt->keyer, &kc);
                }
                mt->state        = MT_ST_THINK;
                mt->state_end_ms = now_ms + (uint32_t)gCwCfg.train.echo_think_s * 1000u;
                mt->think_ms     = now_ms;
                CWK_Reset(&mt->keyer);
                mt->dirty = true;
            }
        }
        return hz;
    }

    /* 8. Active operator keying: FREE, EXPLORE, THINK, ANSWER */
    if (mt->mode == MT_MODE_FREE && MPLAY_IsBusy(&mt->player)) {
        if (left || right || ptt)
            MPLAY_Stop(&mt->player);
        else
            return MPLAY_Step(&mt->player, now_ms);
    }

    /* Recognition time: first play only, up to the first paddle touch */
    if (mt->state == MT_ST_THINK && mt->rt_armed && (left || right || ptt)) {
        const uint32_t rt = now_ms - mt->think_ms;
        mt->rt_ms    = (uint16_t)((rt == 0u) ? 1u : ((rt > 60000u) ? 60000u : rt));
        mt->rt_armed = false;
    }

    cwk_event_t ev;
    const bool kd = CWK_StepEx(&mt->keyer, left, right, ptt, closed_raw, now_us, now_ms, &ev);

    if (ev.type == CWK_EV_DIT) {
        on_keyer_elem(mt, false, ev.mark_ms, now_ms);
    } else if (ev.type == CWK_EV_DAH) {
        on_keyer_elem(mt, true, ev.mark_ms, now_ms);
    } else if (ev.type == CWK_EV_STRAIGHT_DOWN) {
        mt->sk_down_ms = now_ms;
        if (mt->state == MT_ST_THINK) {
            mt->state      = MT_ST_ANSWER;
            mt->answer_len = 0u;
        }
    } else if (ev.type == CWK_EV_STRAIGHT_UP && ev.mark_ms >= MT_SK_NOISE_MS) {
        const uint32_t thr = (uint32_t)mt->sk_dit_ms + (((uint32_t)mt->sk_dah_ms - mt->sk_dit_ms) * 3u) / 8u;
        const bool is_dah = (ev.mark_ms >= thr);
        if (is_dah) {
            uint32_t d = (7u * mt->sk_dah_ms + ev.mark_ms) / 8u;
            if (d < 40u) d = 40u;
            if (d > 2000u) d = 2000u;
            mt->sk_dah_ms = (uint16_t)d;
        } else {
            uint32_t d = (7u * mt->sk_dit_ms + ev.mark_ms) / 8u;
            if (d < 15u) d = 15u;
            if (d > 1000u) d = 1000u;
            mt->sk_dit_ms = (uint16_t)d;
        }
        on_keyer_elem(mt, is_dah, ev.mark_ms, now_ms);
    }

    /* Check inter-char and answer-submit silence gaps */
    if (!kd && CWK_IsIdle(&mt->keyer)) {
        const uint32_t gap_ms = now_ms - mt->last_elem_up_ms;
        if (mt->cur_depth > 0u && gap_ms >= learner_char_gap_ms(mt)) {
            commit_keyed_sym(mt, now_ms);
        }

        if (mt->mode == MT_MODE_FREE) {
            const uint32_t wgap = (uint32_t)CWK_DitMs(mt->sess_key_wpm) * 6u;
            if (mt->free_len > 0u && mt->free_buf[mt->free_len - 1u] != ' ' && gap_ms >= wgap)
                free_append_sym(mt, ' ');
        } else if (mt->state == MT_ST_THINK && !(mt->guided && mt->g_step == GS_EXPLORE)) {
            if ((int32_t)(now_ms - mt->state_end_ms) >= 0) {
                evaluate_answer(mt, true, now_ms);
                return MPLAY_Step(&mt->player, now_ms);
            }
        } else if (mt->state == MT_ST_ANSWER && !(mt->guided && mt->g_step == GS_EXPLORE)) {
            const uint32_t d8   = (uint32_t)CWK_DitMs(mt->sess_key_wpm) * 8u;
            const uint32_t wait = (mt->answer_len >= compact_prompt(mt, NULL, NULL))
                                ? d8
                                : (((uint32_t)gCwCfg.train.echo_wait_ds * 100u > d8)
                                   ? (uint32_t)gCwCfg.train.echo_wait_ds * 100u : d8);
            if (mt->cur_depth == 0u && mt->answer_len > 0u && gap_ms >= wait) {
                evaluate_answer(mt, false, now_ms);
                return MPLAY_Step(&mt->player, now_ms);
            }
        }
    }

    if (!kd) return 0u;
    /* Apply Morserino-32 Tone Shift to operator's reply in Echo modes */
    const bool apply_shift = (mt->mode == MT_MODE_ECHO || mt->mode == MT_MODE_KOCH_ECHO || auto_pauses(mt));
    return apply_shift ? MPLAY_ApplyToneShift(gCwCfg.pitch_hz, gCwCfg.tone_shift)
                       : gCwCfg.pitch_hz;
}

/* ---- User Actions ------------------------------------------------------- */
void MT_ActionStartOrPause(mtrain_t *mt, uint32_t now_ms)
{
    if (mt->state == MT_ST_SUMMARY && mt->mode == MT_MODE_TODAY) {
        today_begin(mt, now_ms);
        return;
    }
    if (mt->state == MT_ST_ARMED || mt->state == MT_ST_SUMMARY) {
        mt->gen_words_sent = 0u;
        mt->sess_done      = 0u;
        mt->sess_right     = 0u;
        mt->sess_errors    = 0u;
        mt->sess_start_ms  = now_ms;
        if (mt->state == MT_ST_SUMMARY && mt->guided)
            guided_enter_step(mt, mt->g_step, now_ms);
        else
            prepare_next_prompt(mt, now_ms);
    } else if (mt->state == MT_ST_PAUSED) {
        end_pause(mt, now_ms);
        mt->state = mt->resume_state;
        if (mt->state == MT_ST_PLAY)
            play_current_prompt(mt, false, now_ms);
        else if (mt->state == MT_ST_THINK)
            mt->state_end_ms = now_ms + (uint32_t)gCwCfg.train.echo_think_s * 1000u;
        mt->dirty = true;
    } else {
        MPLAY_Stop(&mt->player);
        mt->resume_state = mt->state;
        mt->state        = MT_ST_PAUSED;
        begin_pause(mt, now_ms);
        (void)CW_StoreSaveProgress();
        mt->dirty = true;
    }
}

void MT_ActionSetUiHold(mtrain_t *mt, bool hold, uint32_t now_ms)
{
    if (hold && !mt->paused_by_ui && mt->state != MT_ST_PAUSED) {
        MPLAY_Stop(&mt->player);
        mt->resume_state = mt->state;
        mt->state        = MT_ST_PAUSED;
        mt->paused_by_ui = true;
        begin_pause(mt, now_ms);
        mt->dirty        = true;
    } else if (!hold && mt->paused_by_ui) {
        mt->paused_by_ui = false;
        end_pause(mt, now_ms);
        mt->state        = mt->resume_state;
        if (mt->state == MT_ST_PLAY)
            play_current_prompt(mt, false, now_ms);
        else if (mt->state == MT_ST_THINK)
            mt->state_end_ms = now_ms + (uint32_t)gCwCfg.train.echo_think_s * 1000u;
        mt->dirty = true;
    }
}

void MT_ActionRepeat(mtrain_t *mt, uint32_t now_ms)
{
    if (mt->prompt_len == 0u || mt->state == MT_ST_STEP_DONE) return;
    clear_answer(mt);
    mt->rt_armed = false; /* heard twice: no recognition time */
    play_current_prompt(mt, false, now_ms);
}

void MT_ActionSkip(mtrain_t *mt, uint32_t now_ms)
{
    MPLAY_Stop(&mt->player);
    if (mt->guided && (mt->g_step == GS_PADDLE || mt->g_step == GS_EXPLORE)) {
        guided_advance(mt, now_ms);
        return;
    }
    if (mt->mode == MT_MODE_TODAY && mt->t_block == TB_INTRO && mt->t_cnt > 0u) {
        mt->g_intro_idx++; /* otherwise the same new character comes straight back */
        mt->g_learn_streak = 0u;
    }
    prepare_next_prompt(mt, now_ms);
}

void MT_ActionChoose(mtrain_t *mt, uint8_t idx, uint32_t now_ms)
{
    if (!mt->choice || mt->state != MT_ST_THINK || idx > 3u)
        return;
    mt->answer[0]  = mt->ch_opt[idx];
    mt->answer_len = 1u;
    evaluate_answer(mt, false, now_ms);
}

void MT_ActionSubmit(mtrain_t *mt, uint32_t now_ms)
{
    if (mt->state == MT_ST_ANSWER || mt->state == MT_ST_THINK)
        evaluate_answer(mt, false, now_ms);
}

void MT_ActionAdjustWpm(mtrain_t *mt, int8_t delta)
{
    if (mt->mode == MT_MODE_FREE) {
        int v = (int)mt->sess_key_wpm + delta;
        if (v < 5) v = 5;
        if (v > 60) v = 60;
        mt->sess_key_wpm  = (uint8_t)v;
        gCwCfg.keyer.wpm  = (uint8_t)v;
        gCwCfg.train.key_wpm = (uint8_t)v;
        CWK_ApplyCfg(&mt->keyer, &gCwCfg.keyer);
    } else {
        int v = (int)mt->sess_listen_wpm + delta;
        if (v < 5) v = 5;
        if (v > 60) v = 60;
        mt->sess_listen_wpm     = (uint8_t)v;
        gCwCfg.train.listen_wpm = (uint8_t)v;
        if (mt->sess_pace_wpm > mt->sess_listen_wpm) {
            mt->sess_pace_wpm     = mt->sess_listen_wpm;
            gCwCfg.train.pace_wpm = mt->sess_pace_wpm;
        }
    }
    mt->dirty = true;
}

void MT_ActionPreviewStep(mtrain_t *mt, int8_t delta, uint32_t now_ms)
{
    if (mt->mode != MT_MODE_KOCH_PREVIEW || mt->course_len == 0u)
        return;
    int idx = (int)mt->preview_idx + delta;
    if (idx < 0) idx = (int)mt->course_len - 1;
    if (idx >= (int)mt->course_len) idx = 0;
    mt->preview_idx = (uint8_t)idx;
    prepare_next_prompt(mt, now_ms);
}

void MT_ActionCyclePromptMode(mtrain_t *mt)
{
    if (auto_pauses(mt)) return; /* Guided and Today score copying: never show the prompt */
    if (mt->mode == MT_MODE_GEN || mt->mode == MT_MODE_KOCH_GEN) {
        gCwCfg.train.gen_display = (uint8_t)((gCwCfg.train.gen_display + 1u) % GDISP_COUNT);
    } else {
        gCwCfg.train.echo_prompt = (uint8_t)((gCwCfg.train.echo_prompt + 1u) % EPROMPT_COUNT);
        mt->reveal_prompt = (gCwCfg.train.echo_prompt != EPROMPT_SOUND);
    }
    mt->dirty = true;
}

void MT_ActionSwapPaddles(mtrain_t *mt)
{
    gCwCfg.keyer.swap = !gCwCfg.keyer.swap;
    CWK_ApplyCfg(&mt->keyer, &gCwCfg.keyer);
    if (mt->pchk_stage == MT_PCHK_SWAP_OFFER) {
        mt->pchk_stage = MT_PCHK_DIT;
        strcpy(mt->hint_line, "SWAPPED! TAP LEFT");
    }
    (void)CW_StoreSaveSettings();
    mt->dirty = true;
}

bool MT_ActionAddNextChar(mtrain_t *mt, uint32_t now_ms)
{
    if (!MT_UnlockNextLesson())
        return false;
    load_active_course(mt);
    mt->recommend_next = false;
    mt->g_learn_streak = 0u;
    if (mt->mode == MT_MODE_TODAY)
        today_set_block(mt, TB_INTRO, now_ms);
    if (mt->mode == MT_MODE_KOCH_LEARN || mt->mode == MT_MODE_KOCH_ECHO || mt->mode == MT_MODE_KOCH_GEN ||
        mt->mode == MT_MODE_TODAY)
        prepare_next_prompt(mt, now_ms);
    mt->dirty = true;
    return true;
}

void MT_ActionFinishSummary(mtrain_t *mt, uint32_t now_ms)
{
    (void)now_ms;
    MPLAY_Stop(&mt->player);
    CWK_Reset(&mt->keyer);
    save_guided_checkpoint(mt);
    strcpy(mt->step_title, "SESSION SUMMARY");
    MT_ComputeRecommendation(mt);
    today_count_session(mt);
    (void)CW_StoreSaveProgress();
    (void)CW_StoreSaveLearn();
    mt->state = MT_ST_SUMMARY;
    mt->dirty = true;
}

bool MT_ActionApplyRec(mtrain_t *mt, uint32_t now_ms)
{
    mt->gen_words_sent = 0u;
    mt->sess_done      = 0u;
    mt->sess_right     = 0u;
    mt->sess_errors    = 0u;
    mt->sess_start_ms  = now_ms;

    switch (mt->rec_kind) {
        case MT_REC_UNLOCK_LEARN:
            if (MT_UnlockNextLesson()) {
                load_active_course(mt);
                mt->mode           = MT_MODE_KOCH_LEARN;
                mt->koch_active    = true;
                mt->g_learn_streak = 0u;
                mt->recommend_next = false;
                prepare_next_prompt(mt, now_ms);
            } else {
                prepare_next_prompt(mt, now_ms);
            }
            return false;

        case MT_REC_GUIDED_NEXT:
            guided_enter_step(mt, mt->g_step, now_ms);
            return false;

        case MT_REC_DRILL_WEAK: {
            uint8_t weak[6];
            const uint8_t nw = collect_weak_chars(mt, weak, 5u, NULL);
            if (nw > 0u) {
                gCwProg.practice_len = nw;
                for (uint8_t i = 0u; i < nw; i++)
                    gCwProg.practice_set[i] = weak[i];
                (void)CW_StoreSaveProgress();
            }
            gCwCfg.train.source = TSRC_PRACTICE;
            mt->mode            = MT_MODE_ECHO;
            mt->koch_active     = false;
            mt->guided          = false;
            prepare_next_prompt(mt, now_ms);
            return false;
        }

        case MT_REC_TRY_WORDS:
            gCwCfg.train.source = TSRC_WORDS;
            (void)CW_StoreSaveSettings();
            prepare_next_prompt(mt, now_ms);
            return false;

        case MT_REC_PACE_UP:
            if (gCwCfg.train.pace_wpm < gCwCfg.train.listen_wpm) {
                gCwCfg.train.pace_wpm++;
                mt->sess_pace_wpm = gCwCfg.train.pace_wpm;
                (void)CW_StoreSaveSettings();
            }
            prepare_next_prompt(mt, now_ms);
            return false;

        case MT_REC_TODAY_DONE:
            today_begin(mt, now_ms);
            return false;

        case MT_REC_TRY_QSO:
            return true; /* main loop switches directly into QSO Bot! */

        case MT_REC_CONTINUE:
        default:
            prepare_next_prompt(mt, now_ms);
            return false;
    }
}

void MT_ActionFreeClear(mtrain_t *mt)
{
    mt->free_len    = 0u;
    mt->free_buf[0] = '\0';
    mt->cur_code    = 1u;
    mt->cur_depth   = 0u;
    mt->cur_dahs    = 0u;
    mt->cur_pat[0]  = '\0';
    mt->dirty       = true;
}

void MT_ActionFreePlayMem(mtrain_t *mt, uint8_t mem_idx, uint32_t now_ms)
{
    if (mem_idx >= CW_MEM_COUNT || !gCwCfg.memories[mem_idx][0])
        return;
    MPLAY_SetTiming(&mt->player, mt->sess_key_wpm, mt->sess_key_wpm,
                    false, 3u, 7u, 0u, gCwCfg.pitch_hz, 0u);
    MPLAY_StartText(&mt->player, gCwCfg.memories[mem_idx], gCwCfg.my_call, false, now_ms);
    mt->dirty = true;
}
