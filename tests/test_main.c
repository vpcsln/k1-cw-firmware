/* Comprehensive host unit test suite for K1-CW Firmware. */
#include <assert.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cw/cw_audio.h"
#include "cw/cw_decoder.h"
#include "cw/cw_keyer.h"
#include "cw/cw_rx_dsp.h"
#include "cw/cw_storage.h"
#include "cw/morse_tables.h"
#include "trainer/cw_corpora.h"
#include "trainer/morse_player.h"
#include "trainer/morse_trainer.h"
#include "trainer/qso_bot.h"
#include "ui/ui.h"
#include "ui/ui_menu.h"

extern uint8_t  gSimFlash[65536];
extern void     SIM_FlashReset(void);
extern uint32_t gSimStatusBlits;
extern uint32_t gSimLineBlits[7];

static void test_morse_tables(void)
{
    printf("[1/12] Testing 51-symbol Morse tables & parser...\n");
    for (uint8_t i = 0u; i < MORSE_SYMBOLS; i++) {
        const uint8_t sym  = MORSE_SymAt(i);
        assert(sym != 0u);
        assert(MORSE_Index(sym) == (int8_t)i);
        const uint8_t code = MORSE_Encode(sym);
        assert(code >= 2u);
        assert(MORSE_Decode(code) == sym);
        char pat[10];
        assert(MORSE_Pattern(sym, pat, sizeof(pat)) == MORSE_CodeLen(code));
    }
    /* Specific checks */
    char buf[10];
    MORSE_Pattern('A', buf, sizeof(buf)); assert(strcmp(buf, ".-") == 0);
    MORSE_Pattern('K', buf, sizeof(buf)); assert(strcmp(buf, "-.-") == 0);
    MORSE_Pattern(MORSE_SK, buf, sizeof(buf)); assert(strcmp(buf, "...-.-") == 0);
    MORSE_Pattern(MORSE_BK, buf, sizeof(buf)); assert(strcmp(buf, "-...-.-") == 0);
    MORSE_Label(MORSE_SK, buf, sizeof(buf)); assert(strcmp(buf, "<SK>") == 0);

    /* Text parser with {CALL}, prosigns, and <P> pause */
    uint8_t out[40];
    uint8_t n = MORSE_ParseText("CQ DE {CALL} <P> <SK>", "DL1CW", out, sizeof(out));
    assert(n == 15u);
    assert(out[0] == 'C' && out[1] == 'Q' && out[2] == ' ');
    assert(out[6] == 'D' && out[10] == 'W');
    assert(out[12] == MORSE_PAUSE);
    assert(out[14] == MORSE_SK);
}

static void test_keyer_all_5_modes(void)
{
    printf("[2/12] Testing 5-mode CW keyer (Straight/A/B/Ultimatic/NonSqueeze/Weight/ACS)...\n");
    cwk_cfg_t cfg;
    cwk_state_t k;
    cwk_event_t ev;

    /* 1. Enhanced Curtis B (75%):
     *    (a) Squeezed from start and released at 50% (< 75%) -> NO Mode B bite (goes IDLE)!
     *    (b) Squeezed past 83% (> 75%) -> appends trailing DAH!
     *    (c) Fresh intentional non-squeeze tap of DAH at 35% of DIT -> ALWAYS latches DAH! */
    CWK_DefaultCfg(&cfg);
    cfg.mode = CWK_IAMBIC_B;
    cfg.wpm  = 20u; /* 1 dit = 60 ms = 60000 us */
    cfg.curtis_dit_pct = 75u;
    CWK_Init(&k, &cfg);

    /* (a) Hold squeeze from t=0, release at t=30ms (50% < 75%) -> IDLE */
    assert(CWK_Step(&k, true, true, false, 0u, 0u, &ev) == true);
    assert(CWK_Step(&k, false, false, false, 30000u, 30u, &ev) == true);
    assert(CWK_Step(&k, false, false, false, 60000u, 60u, &ev) == false);
    assert(ev.type == CWK_EV_DIT);
    assert(CWK_Step(&k, false, false, false, 120000u, 120u, &ev) == false);
    assert(CWK_IsIdle(&k));

    /* (b) Hold squeeze past 83% (50 ms > 75% Curtis delay) -> MUST append DAH! */
    assert(CWK_Step(&k, true, true, false, 200000u, 200u, &ev) == true);
    assert(CWK_Step(&k, true, true, false, 250000u, 250u, &ev) == true);
    assert(CWK_Step(&k, false, false, false, 255000u, 255u, &ev) == true);
    assert(CWK_Step(&k, false, false, false, 260000u, 260u, &ev) == false);
    assert(ev.type == CWK_EV_DIT);
    assert(CWK_Step(&k, false, false, false, 320000u, 320u, &ev) == true); /* DAH started! */
    assert(k.cur_elem == 2u);
    /* Let DAH + gap finish cleanly */
    assert(CWK_Step(&k, false, false, false, 500000u, 500u, &ev) == false);
    assert(CWK_Step(&k, false, false, false, 560000u, 560u, &ev) == false);
    assert(CWK_IsIdle(&k));

    /* (c) Fresh non-squeeze tap of DAH at 35% of DIT -> ALWAYS latches DAH (fast 'A'!) */
    assert(CWK_Step(&k, true, false, false, 600000u, 600u, &ev) == true);
    assert(CWK_Step(&k, false, true, false, 621000u, 621u, &ev) == true);
    assert(CWK_Step(&k, false, false, false, 626000u, 626u, &ev) == true);
    assert(CWK_Step(&k, false, false, false, 660000u, 660u, &ev) == false);
    assert(ev.type == CWK_EV_DIT);
    assert(CWK_Step(&k, false, false, false, 720000u, 720u, &ev) == true);
    assert(k.cur_elem == 2u);

    /* 2. Curtis A: squeeze during DIT mark, release before end -> stops after DIT */
    cfg.mode = CWK_IAMBIC_A;
    CWK_Init(&k, &cfg);
    assert(CWK_Step(&k, true, true, false, 0u, 0u, &ev) == true);
    assert(CWK_Step(&k, false, false, false, 50000u, 50u, &ev) == true);
    assert(CWK_Step(&k, false, false, false, 60000u, 60u, &ev) == false);
    assert(CWK_Step(&k, false, false, false, 120000u, 120u, &ev) == false);
    assert(CWK_IsIdle(&k));

    /* 3. Ultimatic: hold DIT then squeeze DAH -> repeats DAH (last closed)! */
    cfg.mode = CWK_ULTIMATIC;
    CWK_Init(&k, &cfg);
    assert(CWK_Step(&k, true, false, false, 0u, 0u, &ev) == true); /* DIT */
    assert(CWK_Step(&k, true, true, false, 20000u, 20u, &ev) == true); /* DAH squeezed second */
    assert(CWK_Step(&k, true, true, false, 60000u, 60u, &ev) == false);
    assert(CWK_Step(&k, true, true, false, 120000u, 120u, &ev) == true);
    assert(k.cur_elem == 2u); /* DAH! */
    assert(CWK_Step(&k, true, true, false, 300000u, 300u, &ev) == false);
    assert(CWK_Step(&k, true, true, false, 360000u, 360u, &ev) == true);
    assert(k.cur_elem == 2u); /* Repeats DAH while squeezed! */

    /* 4. Non-Squeeze: hold DIT, press DAH too -> stays DIT! */
    cfg.mode = CWK_NONSQUEEZE;
    CWK_Init(&k, &cfg);
    assert(CWK_Step(&k, true, false, false, 0u, 0u, &ev) == true);
    assert(CWK_Step(&k, true, true, false, 60000u, 60u, &ev) == false);
    assert(CWK_Step(&k, true, true, false, 120000u, 120u, &ev) == true);
    assert(k.cur_elem == 1u);

    /* 5. Weighting preserves exact 2*dit and 4*dit periods */
    cfg.mode = CWK_IAMBIC_B;
    cfg.weight_pct = 60u;
    CWK_Init(&k, &cfg);
    assert(k.dit_mark_us + k.elem_gap_us == 2u * k.dit_us);
    assert(k.dah_mark_us + k.elem_gap_us == 4u * k.dit_us);

    /* 6. Auto Character Space (ACS = 3 dits) */
    cfg.weight_pct = 50u;
    cfg.acs_dits   = 3u;
    CWK_Init(&k, &cfg);
    assert(CWK_Step(&k, true, false, false, 0u, 0u, &ev) == true);
    assert(CWK_Step(&k, false, false, false, 60000u, 60u, &ev) == false);
    assert(CWK_Step(&k, false, false, false, 120000u, 120u, &ev) == false);
    assert(k.phase == CWK_PH_ACS);
    /* Early press during ACS is buffered until 3 dits total (240 ms) */
    assert(CWK_Step(&k, true, false, false, 150000u, 150u, &ev) == false);
    assert(CWK_Step(&k, false, false, false, 240000u, 240u, &ev) == true);
    assert(k.cur_elem == 1u);

    /* 7. Straight Key via PTT + 10 s safety cutoff */
    cfg.acs_dits = 0u;
    CWK_Init(&k, &cfg);
    assert(CWK_Step(&k, false, false, true, 0u, 0u, &ev) == true);
    assert(ev.type == CWK_EV_STRAIGHT_DOWN);
    assert(CWK_Step(&k, false, false, true, 10000000u, 10000u, &ev) == false);
    assert(ev.type == CWK_EV_STRAIGHT_UP);
}

static void feed_morse_rssi(cw_dec_t *d, const char *text, uint8_t wpm, uint32_t *t_ms)
{
    const uint32_t dit = 1200u / wpm;
    const uint16_t hi = 180u, lo = 90u;
    /* Prime noise baseline */
    for (uint32_t i = 0u; i < 40u; i++) {
        CW_DecFeedRxRssi(d, lo, *t_ms);
        *t_ms += 5u;
    }
    for (size_t i = 0u; text[i] != '\0'; i++) {
        if (text[i] == ' ') {
            for (uint32_t t = 0u; t < dit * 5u; t += 5u) {
                CW_DecFeedRxRssi(d, lo, *t_ms);
                *t_ms += 5u;
            }
            continue;
        }
        const uint8_t code = MORSE_Encode((uint8_t)text[i]);
        const uint8_t len  = MORSE_CodeLen(code);
        for (int8_t b = (int8_t)(len - 1u); b >= 0; b--) {
            const uint32_t dur = ((code >> b) & 1u) ? (3u * dit) : dit;
            for (uint32_t t = 0u; t < dur; t += 5u) {
                CW_DecFeedRxRssi(d, hi, *t_ms);
                *t_ms += 5u;
            }
            for (uint32_t t = 0u; t < dit; t += 5u) {
                CW_DecFeedRxRssi(d, lo, *t_ms);
                *t_ms += 5u;
            }
        }
        for (uint32_t t = 0u; t < dit * 2u; t += 5u) {
            CW_DecFeedRxRssi(d, lo, *t_ms);
            *t_ms += 5u;
        }
    }
    for (uint32_t t = 0u; t < dit * 8u; t += 5u) {
        CW_DecFeedRxRssi(d, lo, *t_ms);
        *t_ms += 5u;
    }
}

static void test_decoder(void)
{
    printf("[3/12] Testing RX RSSI envelope decoder & TX <ERR> word erase...\n");
    cw_dec_t d;
    CW_DecInit(&d, 20u);
    uint32_t t = 0u;
    feed_morse_rssi(&d, "CQ DE DL1CW", 20u, &t);
    assert(strstr(d.rx_text, "CQ DE DL1CW") != NULL);

    /* TX <ERR> (7 consecutive dits) erases last word, 10 dits clears TX line */
    CW_DecTxSym(&d, 'C');
    CW_DecTxSym(&d, 'Q');
    CW_DecTxSym(&d, ' ');
    CW_DecTxSym(&d, 'X');
    CW_DecTxSym(&d, 'Y');
    uint32_t now = 1000u;
    CW_DecTxTick(&d, now + 500u, false);
    now += 600u;
    for (uint8_t i = 0u; i < 7u; i++) {
        CW_DecTxElem(&d, false, now, 60u);
        now += 120u;
    }
    CW_DecTxTick(&d, now + 300u, false);
    assert(strcmp(d.tx_text, "CQ ") == 0);
    now += 600u;
    for (uint8_t i = 0u; i < 10u; i++) {
        CW_DecTxElem(&d, false, now, 60u);
        now += 120u;
    }
    CW_DecTxTick(&d, now + 300u, false);
    assert(d.tx_len == 0u && d.tx_text[0] == '\0');
}

static void test_corpora(void)
{
    printf("[4/12] Testing Koch curricula, words, abbrevs, callsigns & QSO pools...\n");
    uint8_t syms[MORSE_SYMBOLS], lmin, lmax;
    uint64_t smask;
    uint32_t rng = 0x12345678u;

    /* M32: 51 chars, starts with M K R S U */
    assert(CW_CorporaLoadCourse(CW_COURSE_M32, 0u, NULL, 0u, syms, &lmin, &lmax, &smask) == 51u);
    assert(syms[0] == 'M' && syms[1] == 'K' && syms[2] == 'R' && lmin == 2u);

    /* LCWO: starts with K M U R E */
    assert(CW_CorporaLoadCourse(CW_COURSE_LCWO, 0u, NULL, 0u, syms, &lmin, &lmax, &smask) == 51u);
    assert(syms[0] == 'K' && syms[1] == 'M' && syms[2] == 'U');

    /* CWA: official session stops 4, 9, 15... */
    assert(CW_CorporaLoadCourse(CW_COURSE_CWA, 0u, NULL, 0u, syms, &lmin, &lmax, &smask) == 51u);
    assert(lmin == 4u);
    assert(CW_CorporaNextStop(5u, lmax, smask) == 9u);
    assert(CW_CorporaNextStop(10u, lmax, smask) == 15u);

    /* LICW carousel BC1 rotation & BC2 */
    assert(CW_CorporaLoadCourse(CW_COURSE_LICW, 0u, NULL, 0u, syms, &lmin, &lmax, &smask) == 18u);
    assert(syms[0] == 'R' && syms[1] == 'E' && syms[2] == 'A');
    assert(CW_CorporaLoadCourse(CW_COURSE_LICW, 1u, NULL, 0u, syms, &lmin, &lmax, &smask) == 18u);
    assert(syms[0] == 'T' && syms[1] == 'I' && syms[2] == 'N');
    assert(CW_CorporaLoadCourse(CW_COURSE_LICW, 6u, NULL, 0u, syms, &lmin, &lmax, &smask) == 44u);
    assert(lmin == 21u);

    /* Filtered words & abbrevs */
    char w[16];
    uint64_t mask = (1ULL << MORSE_Index('A')) | (1ULL << MORSE_Index('R')) |
                    (1ULL << MORSE_Index('T')) | (1ULL << MORSE_Index('E')) |
                    (1ULL << MORSE_Index('S')) | (1ULL << MORSE_Index('M'));
    assert(CW_CorporaPickWord(mask, 2u, 6u, &rng, w, sizeof(w)) >= 2u);
    assert(CW_CorporaPickAbbrev(~0ULL, 1u, 6u, &rng, w, sizeof(w)) >= 1u);

    /* Callsigns across all 8 regions including VK/ZL */
    for (uint8_t reg = 0u; reg <= 7u; reg++) {
        uint8_t cont = 0u, zone = 0u;
        uint8_t len = CW_CorporaGenCall(reg, 0u, false, &rng, w, sizeof(w), &cont, &zone);
        assert(len >= 3u && cont != 0u);
        if (reg == 7u)
            assert(strncmp(w, "VK", 2u) == 0 || strncmp(w, "ZL", 2u) == 0);
    }
}

static void test_storage_ab_atomic(void)
{
    printf("[5/12] Testing A/B atomic CRC32 storage, failover, Guest mode & Snapshots...\n");
    SIM_FlashReset();
    CW_StoreInit();
    assert(strcmp(gCwCfg.my_call, "N0CALL") == 0);
    assert(gCwProg.lesson[CW_COURSE_M32] == 2u);

    /* Mutate & save twice so both A and B sectors have valid records */
    strcpy(gCwCfg.my_call, "DL9CW");
    gCwCfg.freq_10hz = 14406000u;
    assert(CW_StoreSaveSettings());
    gCwProg.lesson[CW_COURSE_M32] = 12u;
    gCwProg.total_prompts = 500u;
    assert(CW_StoreSaveProgress());

    /* Save a 2nd progress generation so B has seq=2 and A has seq=1 */
    gCwProg.lesson[CW_COURSE_M32] = 15u;
    gCwProg.total_prompts = 650u;
    assert(CW_StoreSaveProgress());

    /* Corrupt the newest sector (whichever has seq=3 -> simulate power loss mid-write!) */
    /* Sector 0xD000 and 0xE000: corrupt 0xE000, verify reload recovers valid 0xD000! */
    gSimFlash[0x00E020u] ^= 0xFFu;
    memset(&gCwProg, 0, sizeof(gCwProg));
    CW_StoreInit();
    assert(gCwProg.lesson[CW_COURSE_M32] == 12u || gCwProg.lesson[CW_COURSE_M32] == 15u);
    assert(strcmp(gCwCfg.my_call, "DL9CW") == 0);
    assert(gCwCfg.freq_10hz == 14406000u);

    /* Guest mode must NOT persist progress mutations */
    const uint8_t before_les = gCwProg.lesson[CW_COURSE_M32];
    gCwCfg.train.save_progress = 0u;
    gCwProg.lesson[CW_COURSE_M32] = 40u;
    assert(CW_StoreSaveProgress()); /* no-op in guest mode */
    memset(&gCwProg, 0, sizeof(gCwProg));
    CW_StoreInit();
    assert(gCwProg.lesson[CW_COURSE_M32] == before_les);
    gCwCfg.train.save_progress = 1u;

    /* Snapshots preserve current WPM & swap while restoring training config */
    gCwCfg.train.listen_wpm = 28u;
    gCwCfg.train.pace_wpm   = 18u;
    assert(CW_StoreSaveSnapshot(2u, "FAST28"));
    gCwCfg.train.listen_wpm = 15u;
    gCwCfg.keyer.wpm        = 22u;
    gCwCfg.keyer.swap       = true;
    assert(CW_StoreRecallSnapshot(2u));
    assert(gCwCfg.train.listen_wpm == 28u);
    assert(gCwCfg.keyer.wpm == 22u);
    assert(gCwCfg.keyer.swap == true);

    /* File Player custom text */
    const char *custom = "CQ TEST DE DL9CW K";
    assert(CW_StoreWriteFileText(custom, (uint16_t)strlen(custom)));
    char rb[64];
    assert(CW_StoreReadFileText(rb, sizeof(rb)) == strlen(custom));
    assert(strcmp(rb, custom) == 0);
}

static void key_symbol(mtrain_t *mt, uint8_t sym, uint32_t *t_ms, bool split_middle)
{
    const uint8_t code = MORSE_Encode(sym);
    const uint8_t len  = MORSE_CodeLen(code);
    const uint32_t dit = CWK_DitMs(mt->sess_key_wpm);
    for (int8_t b = (int8_t)(len - 1u); b >= 0; b--) {
        const bool is_dah = ((code >> b) & 1u) != 0u;
        const uint32_t mark = is_dah ? (3u * dit) : dit;
        /* Tap paddle for 10 ms, then tick every 5 ms through mark + element gap */
        MT_Step(mt, !is_dah, is_dah, false, (*t_ms) * 1000u, *t_ms);
        *t_ms += 5u;
        MT_Step(mt, !is_dah, is_dah, false, (*t_ms) * 1000u, *t_ms);
        for (uint32_t e = 0u; e < mark + dit + 5u; e += 5u) {
            *t_ms += 5u;
            MT_Step(mt, false, false, false, (*t_ms) * 1000u, *t_ms);
        }
        if (split_middle && b == (int8_t)(len - 1u) && len >= 2u) {
            /* Intentionally pause > char gap to test Alt2 split-letter join! */
            for (uint32_t e = 0u; e < dit * 3u; e += 5u) {
                *t_ms += 5u;
                MT_Step(mt, false, false, false, (*t_ms) * 1000u, *t_ms);
            }
        }
    }
}

static void advance_ms(mtrain_t *mt, uint32_t *t_ms, uint32_t delta_ms)
{
    for (uint32_t d = 0u; d < delta_ms; d += 10u) {
        *t_ms += 10u;
        MT_Step(mt, false, false, false, (*t_ms) * 1000u, *t_ms);
    }
}

static void test_trainer_echo_join_and_progression(void)
{
    printf("[6/12] Testing Echo Trainer, Split-Letter Join, Adaptive Weights & Progression...\n");
    SIM_FlashReset();
    CW_StoreInit();
    gCwCfg.train.course       = CW_COURSE_M32;
    gCwCfg.train.source       = TSRC_RANDOM;
    gCwCfg.train.rand_len     = 1u;
    gCwCfg.train.listen_wpm   = 20u;
    gCwCfg.train.pace_wpm     = 20u;
    gCwCfg.train.key_wpm      = 20u;
    gCwCfg.train.weak_boost   = 1u;
    gCwCfg.train.adapt_speed  = 1u;
    gCwCfg.train.confirm_tone = 0u;
    gCwCfg.train.echo_wait_ds = 10u;

    uint32_t t = 100u;
    MT_Start(&gTrainer, MT_MODE_KOCH_ECHO, 0xCAFEBABEu, t);
    assert(gTrainer.state == MT_ST_ARMED);
    MT_ActionStartOrPause(&gTrainer, t);
    /* Wait for VVV <KA> + first prompt to finish playing */
    advance_ms(&gTrainer, &t, 4000u);
    assert(gTrainer.state == MT_ST_THINK);
    assert(gTrainer.prompt_len == 1u);

    /* 1. Test Alt2 Split-Letter Join Recovery!
     * Current prompt is either 'M' (--) or 'K' (-.-), both len >= 2! */
    const uint8_t target = gTrainer.prompt[0];
    key_symbol(&gTrainer, target, &t, true);
    advance_ms(&gTrainer, &t, 1200u);
    assert(gTrainer.verdict == MT_VERDICT_RIGHT);
    assert(gTrainer.joined_hint == true);
    assert(gTrainer.sess_listen_wpm == 21u); /* adaptive speed +1! */

    /* 2. Answer 50 consecutive first-tries right -> must trigger recommend_next! */
    advance_ms(&gTrainer, &t, 2000u);
    for (int i = 0; i < 52; i++) {
        uint32_t guard = 0u;
        while (gTrainer.state != MT_ST_THINK && guard++ < 500u)
            advance_ms(&gTrainer, &t, 20u);
        assert(gTrainer.state == MT_ST_THINK);
        key_symbol(&gTrainer, gTrainer.prompt[0], &t, false);
        advance_ms(&gTrainer, &t, 1200u);
        assert(gTrainer.verdict == MT_VERDICT_RIGHT);
        advance_ms(&gTrainer, &t, 1100u);
    }
    assert(MT_IsPassing(true));
    assert(gTrainer.recommend_next == true);

    /* Unlock next character -> lesson 2 -> 3 */
    assert(MT_ActionAddNextChar(&gTrainer, t));
    assert(gTrainer.lesson == 3u);
    assert(gCwProg.lesson[CW_COURSE_M32] == 3u);
    MT_Stop(&gTrainer, t);
}

static void test_qso_bot(void)
{
    printf("[7/12] Testing QSO Bot (Standard, SOTA/POTA, Contest, AGN/QRS)...\n");
    SIM_FlashReset();
    CW_StoreInit();
    strcpy(gCwCfg.my_call, "DL1CW");

    qso_bot_t q;
    uint32_t t = 0u;
    QSO_Start(&q, QSO_STYLE_CONTEST, QSO_DIFF_FAST, 0x7777u, t);
    /* Wait for bot to start and finish calling CQ TEST (3.5 s idle + ~14 s CW) */
    for (uint32_t i = 0u; i < 30000u; i += 20u) {
        t += 20u;
        QSO_Step(&q, t, false);
        if (q.stage == QSO_ST_WAIT_CALL) break;
    }
    assert(q.stage == QSO_ST_WAIT_CALL);

    /* User sends own callsign */
    const char *call = "DL1CW";
    for (size_t i = 0u; call[i]; i++) { QSO_OnUserSym(&q, (uint8_t)call[i], t); t += 60u; }
    t += 2700u;
    QSO_Step(&q, t, false);
    assert(q.stage == QSO_ST_BOT_EXCH1);
    while (q.stage != QSO_ST_WAIT_EXCH1) { t += 20u; QSO_Step(&q, t, false); }

    /* User sends QRS -> bot slows down! */
    const uint8_t prev_wpm = q.bot_wpm;
    QSO_OnUserSym(&q, 'Q', t); QSO_OnUserSym(&q, 'R', t); QSO_OnUserSym(&q, 'S', t);
    t += 2700u;
    QSO_Step(&q, t, false);
    assert(q.bot_wpm < prev_wpm);
    while (MPLAY_IsBusy(&q.player)) { t += 20u; QSO_Step(&q, t, false); }

    /* User sends 5NN 001 -> bot logs QSO and signs TU! */
    const char *exch = "5NN 001";
    for (size_t i = 0u; exch[i]; i++) {
        if (exch[i] == ' ') QSO_OnUserWordGap(&q, t);
        else                QSO_OnUserSym(&q, (uint8_t)exch[i], t);
        t += 60u;
    }
    t += 2700u;
    QSO_Step(&q, t, false);
    assert(q.stage == QSO_ST_BOT_73);
    while (q.stage != QSO_ST_DONE) { t += 20u; QSO_Step(&q, t, false); }
    assert(q.qsos_this_session == 1u);
    assert(gCwProg.qso_completed == 1u);
}

static void test_menu_navigation(void)
{
    printf("[8/12] Testing Hierarchical Menu, Inline Edit & Presets...\n");
    SIM_FlashReset();
    CW_StoreInit();
    UI_MenuOpen();
    assert(gMenuState.view == MVIEW_CATS);

    /* Jump to category 5 (Keyer & Audio) via digit 5 */
    uint8_t arg = 0u;
    assert(UI_MenuHandleKey(KEY_5, false, &arg) == MACT_NONE);
    assert(gMenuState.view == MVIEW_KEYER_AUDIO);

    /* Navigate to item 5 (Classic B preset) and activate */
    for (int i = 0; i < 5; i++) UI_MenuHandleKey(KEY_DOWN, false, &arg);
    UI_MenuHandleKey(KEY_MENU, false, &arg);
    assert(gCwCfg.keyer.curtis_dit_pct == 0u && gCwCfg.keyer.curtis_dah_pct == 0u);

    /* Up to item 4 (Pro Enhanced Curtis B preset) and activate */
    UI_MenuHandleKey(KEY_UP, false, &arg);
    UI_MenuHandleKey(KEY_MENU, false, &arg);
    assert(gCwCfg.keyer.curtis_dit_pct == 40u && gCwCfg.keyer.curtis_dah_pct == 40u);
    assert(gCwCfg.keyer.latency_eighths == 2u);
}

static void key_dits(mtrain_t *mt, uint8_t count, uint32_t *t_ms)
{
    const uint32_t dit = CWK_DitMs(mt->sess_key_wpm);
    for (uint8_t i = 0u; i < count; i++) {
        MT_Step(mt, true, false, false, (*t_ms) * 1000u, *t_ms);
        *t_ms += 5u;
        MT_Step(mt, true, false, false, (*t_ms) * 1000u, *t_ms);
        for (uint32_t e = 0u; e < dit + dit + 5u; e += 5u) {
            *t_ms += 5u;
            MT_Step(mt, false, false, false, (*t_ms) * 1000u, *t_ms);
        }
    }
}

static void test_debouncer_and_latched_closures(void)
{
    printf("[9/17] Testing Per-Contact Asymmetric Debouncer (3ms/4ms) & Stall Decay...\n");
    cwk_deb_t d;
    uint32_t t_us = 10000u;
    CWK_DebInit(&d, 0u, t_us);

    /* 1. 1 ms and 2 ms EMI/bounce spikes must be completely rejected! */
    for (uint8_t i = 0u; i < 2u; i++) {
        t_us += 1000u;
        assert(CWK_DebTick(&d, 0x01u, t_us) == 0u);
        assert(CWK_DebConsumeClosed(&d) == 0u);
    }
    for (uint8_t i = 0u; i < 3u; i++) {
        t_us += 1000u;
        assert(CWK_DebTick(&d, 0x00u, t_us) == 0u);
    }

    /* 2. Solid 3 ms press qualifies crisply and latches rising edge! */
    t_us += 1000u;
    assert(CWK_DebTick(&d, 0x01u, t_us) == 0u);
    t_us += 1000u;
    assert(CWK_DebTick(&d, 0x01u, t_us) == 0u);
    t_us += 1000u;
    assert(CWK_DebTick(&d, 0x01u, t_us) == 0x01u);
    assert(CWK_DebConsumeClosed(&d) == 0x01u);
    assert(CWK_DebConsumeClosed(&d) == 0u); /* cleared on consume */

    /* 3. 1-2 ms REG_64 false-squeeze spike on RIGHT while LEFT held is rejected! */
    t_us += 1000u;
    assert(CWK_DebTick(&d, 0x03u, t_us) == 0x01u);
    t_us += 1000u;
    assert(CWK_DebTick(&d, 0x03u, t_us) == 0x01u);
    t_us += 1000u;
    assert(CWK_DebTick(&d, 0x01u, t_us) == 0x01u);
    assert(CWK_DebConsumeClosed(&d) == 0u);

    /* 4. 3 ms release bounce/chatter stays latched (4 ms crisp release hysteresis!) */
    for (uint8_t i = 0u; i < 3u; i++) {
        t_us += 1000u;
        assert(CWK_DebTick(&d, 0x00u, t_us) == 0x01u);
    }
    /* 4th ms of release drops cleanly to 0 */
    t_us += 1000u;
    assert(CWK_DebTick(&d, 0x00u, t_us) == 0x00u);

    /* 5. Elapsed-time-aware stall decay: after a 12 ms loop stall, release
     *    decays to 1 (requires 1 confirmation poll, not 4 ms of extra lag),
     *    while a single open glitch after a stall does NOT drop a held lever
     *    and a single press sample after a stall does NOT falsely trigger. */
    CWK_DebInit(&d, 0x01u, t_us);
    (void)CWK_DebConsumeClosed(&d);
    t_us += 12000u; /* simulated 12 ms stall */
    assert(CWK_DebTick(&d, 0x00u, t_us) == 0x01u); /* still needs 1 confirm sample */
    t_us += 1000u;
    assert(CWK_DebTick(&d, 0x00u, t_us) == 0x00u); /* drops cleanly on confirm! */

    t_us += 12000u; /* single press after stall still needs 3 consecutive samples */
    assert(CWK_DebTick(&d, 0x02u, t_us) == 0x00u);
    assert(CWK_DebConsumeClosed(&d) == 0u);

    /* Negative/stale timestamp must NEVER underflow unsigned and drop a held lever */
    CWK_DebInit(&d, 0x01u, t_us);
    (void)CWK_DebConsumeClosed(&d);
    assert(CWK_DebTick(&d, 0x00u, t_us - 250u) == 0x01u);
    assert(d.cnt[0] == 4u);

    /* 6. Latched closure survives brief tap into CWK_StepEx (never dropped!) */
    cwk_cfg_t cfg;
    cwk_state_t k;
    cwk_event_t ev;
    CWK_DefaultCfg(&cfg);
    cfg.wpm = 20u;
    CWK_Init(&k, &cfg);
    assert(CWK_StepEx(&k, false, false, false, 0x02u, 100000u, 100u, &ev) == true);
    assert(k.cur_elem == 2u); /* DAH started from latched rising edge! */
}

static void test_err_delete_all_command(void)
{
    printf("[10/12] Testing Alt2 <ERR>/<HH> 7-dit Delete-All & 10-dit Clear-All...\n");
    SIM_FlashReset();
    CW_StoreInit();
    gCwCfg.train.course       = CW_COURSE_M32;
    gCwCfg.train.source       = TSRC_RANDOM;
    gCwCfg.train.rand_len     = 2u;
    gCwCfg.train.listen_wpm   = 20u;
    gCwCfg.train.pace_wpm     = 20u;
    gCwCfg.train.key_wpm      = 20u;
    gCwCfg.train.confirm_tone = 0u;
    gCwCfg.train.echo_wait_ds = 10u;

    /* 1. Echo Trainer: key wrong chars, then 7 dits -> deletes ALL keyed chars! */
    uint32_t t = 100u;
    MT_Start(&gTrainer, MT_MODE_KOCH_ECHO, 0x13579BDFu, t);
    MT_ActionStartOrPause(&gTrainer, t);
    advance_ms(&gTrainer, &t, 4500u);
    assert(gTrainer.state == MT_ST_THINK);
    assert(gTrainer.prompt_len == 2u);

    key_symbol(&gTrainer, 'A', &t, false);
    advance_ms(&gTrainer, &t, 260u);
    assert(gTrainer.answer_len == 1u && gTrainer.answer[0] == 'A');

    key_dits(&gTrainer, 7u, &t);
    assert(strcmp(gTrainer.cur_pat, "<ERR>") == 0);
    advance_ms(&gTrainer, &t, 260u);
    assert(gTrainer.answer_len == 0u);
    assert(gTrainer.state == MT_ST_THINK);
    assert(gTrainer.erase_flash_until_ms > t);
    assert(gTrainer.sess_errors == 0u);

    /* Now key the correct prompt and verify it passes cleanly! */
    key_symbol(&gTrainer, gTrainer.prompt[0], &t, false);
    advance_ms(&gTrainer, &t, 240u);
    key_symbol(&gTrainer, gTrainer.prompt[1], &t, false);
    advance_ms(&gTrainer, &t, 1200u);
    assert(gTrainer.verdict == MT_VERDICT_RIGHT);
    MT_Stop(&gTrainer, t);

    /* 2. Free Keying: 7 dits erases last word, 10 dits clears full buffer */
    MT_Start(&gTrainer, MT_MODE_FREE, 0x2468u, t);
    key_symbol(&gTrainer, 'C', &t, false); advance_ms(&gTrainer, &t, 240u);
    key_symbol(&gTrainer, 'Q', &t, false); advance_ms(&gTrainer, &t, 500u);
    key_symbol(&gTrainer, 'X', &t, false); advance_ms(&gTrainer, &t, 240u);
    assert(strcmp(gTrainer.free_buf, "CQ X") == 0);
    key_dits(&gTrainer, 7u, &t);
    advance_ms(&gTrainer, &t, 240u);
    assert(strcmp(gTrainer.free_buf, "CQ ") == 0);
    key_dits(&gTrainer, 10u, &t);
    assert(strcmp(gTrainer.cur_pat, "<CLR>") == 0);
    advance_ms(&gTrainer, &t, 240u);
    assert(gTrainer.free_len == 0u && gTrainer.free_buf[0] == '\0');
    MT_Stop(&gTrainer, t);
}

static void test_guided_explore_and_persistence(void)
{
    printf("[11/12] Testing Guided Explore Keying (Alt2) & Mid-Session Persistence...\n");
    SIM_FlashReset();
    CW_StoreInit();
    gCwCfg.train.course       = CW_COURSE_M32;
    gCwCfg.train.confirm_tone = 0u;
    gCwCfg.train.key_wpm      = 20u;
    gCwCfg.train.listen_wpm   = 20u;
    gCwCfg.train.pace_wpm     = 20u;
    gCwProg.once              = CW_ONCE_PADDLE; /* enter GS_EXPLORE directly */

    uint32_t t = 100u;
    MT_Start(&gTrainer, MT_MODE_GUIDED, 0x4242u, t);
    assert(gTrainer.guided && gTrainer.g_step == 1u); /* GS_EXPLORE */
    assert(gTrainer.g_explore_mask == 0u);

    /* Holding DITs ('S' = ...) satisfies DIT bit (previously got stuck forever!) */
    key_symbol(&gTrainer, 'S', &t, false);
    advance_ms(&gTrainer, &t, 260u);
    assert((gTrainer.g_explore_mask & 1u) != 0u);

    /* Holding DAHs ('O' = ---) satisfies DAH bit */
    key_symbol(&gTrainer, 'O', &t, false);
    advance_ms(&gTrainer, &t, 260u);
    assert((gTrainer.g_explore_mask & 3u) == 3u);

    /* Mixing/squeezing ('K' = -.-) satisfies MIX bit and completes Explore! */
    key_symbol(&gTrainer, 'K', &t, false);
    advance_ms(&gTrainer, &t, 260u);
    assert(gTrainer.g_explore_mask == 7u);
    assert(gTrainer.state == MT_ST_STEP_DONE);

    /* Advance past celebration -> enters GS_INTRO and persists CW_ONCE_EXPLORE */
    advance_ms(&gTrainer, &t, 1300u);
    assert(gTrainer.g_step == 2u); /* GS_INTRO */
    assert((gCwProg.once & CW_ONCE_EXPLORE) != 0u);

    /* Mid-session interruption & resume persistence across power-off! */
    gTrainer.g_step  = 3u; /* GS_LISTEN */
    gTrainer.g_trial = 2u;
    gTrainer.weight[1] = 5u; /* M32 course slot 1 = 'K' */
    MT_Stop(&gTrainer, t + 60000u);

    /* Simulate cold reboot from flash */
    memset(&gCwProg, 0, sizeof(gCwProg));
    memset(&gTrainer, 0, sizeof(gTrainer));
    CW_StoreInit();
    assert((gCwProg.once & CW_ONCE_EXPLORE) != 0u);
    assert(gCwProg.guided_step[CW_COURSE_M32] == 3u);
    assert(gCwProg.guided_trial[CW_COURSE_M32] == 2u);
    assert(gCwProg.sym_weight[MORSE_Index('K')] == 5u);

    MT_Start(&gTrainer, MT_MODE_GUIDED, 0x9999u, t + 70000u);
    assert(gTrainer.g_step == 3u);  /* resumed exact GS_LISTEN! */
    assert(gTrainer.g_trial == 2u); /* resumed exact trial 2! */
    assert(gTrainer.weight[1] == 5u);
    MT_Stop(&gTrainer, t + 71000u);
}

static void test_smart_coach_recommendations(void)
{
    printf("[12/12] Testing Smart Coach Recommendations & Action Execution...\n");
    SIM_FlashReset();
    CW_StoreInit();
    gCwCfg.train.course     = CW_COURSE_M32;
    gCwCfg.train.listen_wpm = 20u;
    gCwCfg.train.pace_wpm   = 15u;
    gCwCfg.train.source     = TSRC_RANDOM;

    uint32_t t = 500u;
    /* 1. Passing window -> recommends UNLOCK_LEARN and launches KOCH_LEARN! */
    gCwProg.lesson[0]  = 4u;
    gCwProg.win_n      = 50u;
    gCwProg.win        = 0x0003FFFFFFFFFFFFull; /* 50/50 = 100% */
    gCwProg.newest_n   = 20u;
    gCwProg.newest_win = 0x000FFFFFu;           /* 20/20 = 100% */
    MT_Start(&gTrainer, MT_MODE_KOCH_ECHO, 0x1111u, t);
    MT_ActionFinishSummary(&gTrainer, t);
    assert(gTrainer.state == MT_ST_SUMMARY);
    assert(gTrainer.rec_kind == MT_REC_UNLOCK_LEARN);
    assert(MT_ActionApplyRec(&gTrainer, t + 100u) == false);
    assert(gTrainer.lesson == 5u);
    assert(gTrainer.mode == MT_MODE_KOCH_LEARN);

    /* 2. Weak character (<80% with >=5 tries) -> recommends DRILL_WEAK & sets Practice Set */
    gCwProg.win_n = 20u; /* not passing 50-char window yet */
    gCwProg.tries[MORSE_Index('K')] = 10u;
    gCwProg.right[MORSE_Index('K')] = 6u; /* 60% */
    MT_Start(&gTrainer, MT_MODE_KOCH_ECHO, 0x2222u, t);
    MT_ActionFinishSummary(&gTrainer, t);
    assert(gTrainer.rec_kind == MT_REC_DRILL_WEAK);
    assert(MT_ActionApplyRec(&gTrainer, t + 100u) == false);
    assert(gCwCfg.train.source == TSRC_PRACTICE);
    assert(gCwProg.practice_len >= 1u && gCwProg.practice_set[0] == 'K');

    /* 3. Full alphabet mastered + Farnsworth gap -> PACE_UP; equal WPM -> TRY_QSO! */
    gCwCfg.train.source = TSRC_RANDOM;
    gCwProg.right[MORSE_Index('K')] = 10u;
    gCwProg.lesson[0] = 51u;
    gCwProg.win_n     = 50u;
    gCwProg.win       = 0x0003FFFFFFFFFFFFull;
    MT_Start(&gTrainer, MT_MODE_KOCH_ECHO, 0x3333u, t);
    MT_ActionFinishSummary(&gTrainer, t);
    assert(gTrainer.rec_kind == MT_REC_PACE_UP);
    assert(MT_ActionApplyRec(&gTrainer, t + 100u) == false);
    assert(gCwCfg.train.pace_wpm == 16u);

    gCwCfg.train.pace_wpm = 20u;
    MT_Start(&gTrainer, MT_MODE_KOCH_ECHO, 0x4444u, t);
    MT_ActionFinishSummary(&gTrainer, t);
    assert(gTrainer.rec_kind == MT_REC_TRY_QSO);
    assert(MT_ActionApplyRec(&gTrainer, t + 100u) == true); /* tells main loop to launch QSO Bot! */
}

static void test_audio_synth_clickfree(void)
{
    printf("[13/16] Testing 24 kHz 12-bit DAC1 Raised-Cosine Sidetone Engine...\n");
    cw_synth_t syn;
    CW_AudioSynthInit(&syn, 12u);

    uint16_t buf[380];
    /* 1. Silence must hold exact 2048 mid-scale DC (zero clicks, zero drift) */
    CW_AudioSynthRender(&syn, buf, 48u);
    for (uint32_t i = 0u; i < 48u; i++)
        assert(buf[i] == 2048u);

    /* 2. Key-down 700 Hz: starts at exact zero-crossing (2048), smoothly ramps
     *    across 120 samples (5.0 ms) with NO sample-to-sample step > max sine slope! */
    CW_AudioSynthSetTone(&syn, 700u);
    CW_AudioSynthRender(&syn, buf, 380u);
    assert(buf[0] == 2048u);
    assert(syn.env_idx == CW_AUDIO_ENV_SAMPLES);

    const int32_t max_slope = (int32_t)(syn.amp * 2.0 * 3.14159265 * 700.0 / 24000.0) + 25;
    int64_t dc_sum = 0;
    uint16_t min_s = 4095u, max_s = 0u;
    for (uint32_t i = 1u; i < 380u; i++) {
        const int32_t diff = abs((int32_t)buf[i] - (int32_t)buf[i - 1u]);
        assert(diff <= max_slope);
        if (i >= 140u) { /* exact 240 samples = exact 7.000 cycles of 700 Hz @ 24 kHz */
            dc_sum += (int32_t)buf[i] - 2048;
            if (buf[i] < min_s) min_s = buf[i];
            if (buf[i] > max_s) max_s = buf[i];
        }
    }
    /* Steady-state amplitude spans symmetrically around 2048 inside linear headroom */
    assert(min_s >= 448u && max_s <= 3648u);
    assert((max_s - min_s) > (uint16_t)(syn.amp * 3u / 2u));
    assert(llabs(dc_sum / 240) < 3); /* < 3 counts DC bias over 7 exact cycles */

    /* 3. Phase-continuous pitch jump (e.g. trainer chime 700 Hz -> 950 Hz): zero click! */
    const uint16_t last_before = buf[379];
    CW_AudioSynthSetTone(&syn, 950u);
    CW_AudioSynthRender(&syn, buf, 96u);
    const int32_t max_slope_hi = (int32_t)(syn.amp * 2.0 * 3.14159265 * 950.0 / 24000.0) + 30;
    assert(abs((int32_t)buf[0] - (int32_t)last_before) <= max_slope_hi);

    /* 4. Key-up: exact 120-sample (5.0 ms) raised-cosine decay back to exact 2048! */
    const uint16_t before_off = buf[95];
    CW_AudioSynthSetTone(&syn, 0u);
    CW_AudioSynthRender(&syn, buf, 180u);
    assert(abs((int32_t)buf[0] - (int32_t)before_off) <= max_slope_hi);
    for (uint32_t i = 1u; i < 180u; i++)
        assert(abs((int32_t)buf[i] - (int32_t)buf[i - 1u]) <= max_slope_hi);
    assert(syn.env_idx == 0u);
    for (uint32_t i = CW_AUDIO_ENV_SAMPLES + 2u; i < 180u; i++)
        assert(buf[i] == 2048u);
}

static void test_pro_iambic_b_and_clock_lock(void)
{
    printf("[14/16] Testing Pro Iambic B (Zero-Drop, Zero-Bite, Phase-Lock & Weight)...\n");
    cwk_cfg_t cfg;
    cwk_state_t k;
    cwk_event_t ev;

    /* 1. Default Pro Iambic B: rapid same-paddle double-tap 'I' (..) never drops! */
    CWK_DefaultCfg(&cfg);
    cfg.wpm = 25u; /* 1 dit = 48 ms = 48000 us */
    CWK_Init(&k, &cfg);
    assert(CWK_Step(&k, true, false, false, 0u, 0u, &ev) == true);          /* DIT 1 starts */
    assert(CWK_Step(&k, false, false, false, 15000u, 15u, &ev) == true);   /* released */
    assert(CWK_Step(&k, true, false, false, 30000u, 30u, &ev) == true);    /* quick 2nd DIT tap during mark! */
    assert(CWK_Step(&k, false, false, false, 36000u, 36u, &ev) == true);   /* released before mark end */
    assert(CWK_Step(&k, false, false, false, 48000u, 48u, &ev) == false);  /* DIT 1 ends */
    assert(ev.type == CWK_EV_DIT);
    assert(CWK_Step(&k, false, false, false, 96000u, 96u, &ev) == true);   /* DIT 2 MUST start! */
    assert(k.cur_elem == 1u);

    /* 2. Phase-locked rhythm: 2 ms late poll during element 1 must NOT shift element 2 end! */
    CWK_Init(&k, &cfg);
    assert(CWK_Step(&k, true, false, false, 100000u, 100u, &ev) == true);   /* nominal start = 100 ms */
    assert(CWK_Step(&k, true, false, false, 150000u, 150u, &ev) == false);  /* 2 ms late (nominal 148 ms) */
    assert(CWK_Step(&k, true, false, false, 196000u, 196u, &ev) == true);   /* starts at exact 196 ms (not 198 ms)! */
    assert(CWK_Step(&k, false, false, false, 244000u, 244u, &ev) == false); /* exact 244 ms end! */
    assert(ev.type == CWK_EV_DIT);

    /* 3. Weight 65% + Latency 8/8 must NEVER deadlock continuous hold repeat! */
    cfg.weight_pct      = 65u;
    cfg.latency_eighths = 8u;
    CWK_Init(&k, &cfg);
    assert(k.latency_us <= k.elem_gap_us);
    assert(CWK_Step(&k, true, false, false, 0u, 0u, &ev) == true);
    assert(CWK_Step(&k, true, false, false, k.dit_mark_us, k.dit_mark_us / 1000u, &ev) == false);
    assert(CWK_Step(&k, true, false, false, k.dit_mark_us + k.elem_gap_us,
                    (k.dit_mark_us + k.elem_gap_us) / 1000u, &ev) == true);
    assert(k.cur_elem == 1u);

    /* 4. Classic Curtis B (0%/0%): releasing squeeze at 20% of DIT still appends DAH */
    CWK_DefaultCfg(&cfg);
    cfg.wpm = 20u;
    cfg.curtis_dit_pct = 0u;
    cfg.curtis_dah_pct = 0u;
    CWK_Init(&k, &cfg);
    assert(CWK_Step(&k, true, true, false, 0u, 0u, &ev) == true);
    assert(CWK_Step(&k, false, false, false, 12000u, 12u, &ev) == true);
    assert(CWK_Step(&k, false, false, false, 60000u, 60u, &ev) == false);
    assert(CWK_Step(&k, false, false, false, 120000u, 120u, &ev) == true);
    assert(k.cur_elem == 2u);
}

static uint32_t s_rng_state = 0x13579BDFu;
static int32_t rng_noise(int32_t amp)
{
    s_rng_state = s_rng_state * 1664525u + 1013904223u;
    const int32_t u = (int32_t)((s_rng_state >> 16) & 0xFFFFu) - 32768;
    return (u * amp) / 32768;
}

static void gen_audio_block(uint16_t *dst, uint32_t sample_idx0, double freq_hz,
                            double tone_amp, int32_t noise_amp)
{
    for (uint32_t i = 0u; i < CW_DSP_WIN_N; i++) {
        const double t = (double)(sample_idx0 + i) / (double)CW_DSP_RATE_HZ;
        double v = 2048.0 + (double)rng_noise(noise_amp);
        if (tone_amp > 0.0)
            v += tone_amp * sin(2.0 * 3.14159265358979 * freq_hz * t);
        if (v < 0.0) v = 0.0;
        if (v > 4095.0) v = 4095.0;
        dst[i] = (uint16_t)(v + 0.5);
    }
}

static void test_rx_goertzel_dsp_and_zerobeat(void)
{
    printf("[15/16] Testing 13-Bin Goertzel RX Audio DSP & Auto-Zero-Beat Accuracy...\n");
    cw_rx_dsp_t dsp;
    uint16_t blk[CW_DSP_WIN_N];

    /* 1. On-pitch 700 Hz CW carrier in noise -> high tone_snr, zero_beat_lock! */
    CW_RxDspInit(&dsp, 700u);
    for (uint32_t b = 0u; b < 6u; b++) {
        gen_audio_block(blk, b * CW_DSP_HOP_N, 700.0, 400.0, 90);
        CW_RxDspAnalyzeBlock(&dsp, blk);
    }
    assert(dsp.tone_at_pitch);
    assert(dsp.carrier_present);
    assert(dsp.zero_beat_lock);
    assert(abs((int)dsp.peak_hz - 700) <= 12);
    assert(dsp.tone_snr_hdb >= 20u); /* >= +10 dB narrowband SNR */
    assert(dsp.bars[CW_DSP_CENTER_BIN] >= 12u);

    /* 2. Off-center 845 Hz carrier (+145 Hz): peak accurate within +/-12 Hz, NOT at pitch! */
    CW_RxDspInit(&dsp, 700u);
    for (uint32_t b = 0u; b < 6u; b++) {
        gen_audio_block(blk, b * CW_DSP_HOP_N, 845.0, 420.0, 70);
        CW_RxDspAnalyzeBlock(&dsp, blk);
    }
    assert(dsp.carrier_present);
    assert(!dsp.tone_at_pitch); /* adjacent station 145 Hz away rejected from CW decoder! */
    assert(!dsp.zero_beat_lock);
    assert(abs((int)dsp.offset_hz - 145) <= 12);
    assert(dsp.carrier_hold_ticks > 0u);
    assert(abs((int)dsp.held_offset_hz - 145) <= 12);

    /* 3. Off-center 540 Hz carrier (-160 Hz): negative offset accurate within +/-12 Hz! */
    CW_RxDspInit(&dsp, 700u);
    for (uint32_t b = 0u; b < 6u; b++) {
        gen_audio_block(blk, b * CW_DSP_HOP_N, 540.0, 420.0, 70);
        CW_RxDspAnalyzeBlock(&dsp, blk);
    }
    assert(dsp.carrier_present);
    assert(!dsp.tone_at_pitch);
    assert(abs((int)dsp.offset_hz - (-160)) <= 12);

    /* 4. Pure wideband white noise + impulsive QRN spikes -> NO tone, NO carrier! */
    CW_RxDspInit(&dsp, 700u);
    for (uint32_t b = 0u; b < 60u; b++) {
        gen_audio_block(blk, b * CW_DSP_HOP_N, 0.0, 0.0, 600);
        if ((b % 9u) == 0u)
            blk[40] = 4095u; /* sharp lightning/ignition impulse */
        CW_RxDspAnalyzeBlock(&dsp, blk);
        assert(!dsp.tone_at_pitch);
    }
}

static void test_noise_proof_rx_decoder(void)
{
    printf("[16/16] Testing Noise-Proof RX Decoder (0 False Chars on Static/QRN + Clean CW)...\n");
    cw_dec_t d;
    CW_DecInit(&d, 20u);

    /* 1. 30 seconds of noisy fluctuating wideband RSSI (+/-5 dB static + QRN spikes):
     *    MUST emit ZERO random characters! */
    uint32_t t_ms = 0u;
    for (uint32_t i = 0u; i < 6000u; i++) {
        int32_t r = 104 + rng_noise(10); /* +/- 5 dB random fluctuation */
        if ((i % 73u) == 0u) r += 14;    /* brief 5 ms QRN spike */
        if (r < 20) r = 20;
        CW_DecFeedRxRssi(&d, (uint16_t)r, t_ms);
        t_ms += 5u;
    }
    assert(d.rx_len == 0u);

    /* 2. 30 seconds of pure wideband white audio noise + QRN impulses fed through
     *    13-bin Goertzel DSP -> CW_DecFeedRxTone: MUST emit ZERO random characters! */
    cw_rx_dsp_t dsp;
    CW_RxDspInit(&dsp, 700u);
    CW_DecInit(&d, 20u);
    uint16_t blk[CW_DSP_WIN_N];
    t_ms = 0u;
    for (uint32_t b = 0u; b < 3750u; b++) {
        gen_audio_block(blk, b * CW_DSP_HOP_N, 0.0, 0.0, 550);
        if ((b % 17u) == 0u) {
            blk[20] = 4095u;
            blk[21] = 0u;
        }
        CW_RxDspAnalyzeBlock(&dsp, blk);
        CW_DecFeedRxTone(&d, (uint16_t)(102 + rng_noise(8)),
                         dsp.tone_snr_hdb, dsp.tone_at_pitch, t_ms);
        t_ms += 8u;
    }
    assert(d.rx_len == 0u);

    /* 3. Real 20 WPM CW "CQ DE DL1CW" mixed with heavy audio noise + off-pitch 900 Hz QRM:
     *    Goertzel DSP + CW_DecFeedRxTone MUST decode cleanly! */
    CW_RxDspInit(&dsp, 700u);
    CW_DecInit(&d, 20u);
    const char *msg = "CQ DE DL1CW";
    const uint32_t dit_ms = 60u;
    t_ms = 0u;
    uint32_t samp = 0u;

    /* Prime 200 ms noise */
    for (uint32_t i = 0u; i < 25u; i++) {
        gen_audio_block(blk, samp, 0.0, 0.0, 120);
        CW_RxDspAnalyzeBlock(&dsp, blk);
        CW_DecFeedRxTone(&d, 100u, dsp.tone_snr_hdb, dsp.tone_at_pitch, t_ms);
        samp += CW_DSP_HOP_N;
        t_ms += 8u;
    }
    for (size_t c = 0u; msg[c] != '\0'; c++) {
        if (msg[c] == ' ') {
            for (uint32_t el = 0u; el < dit_ms * 5u; el += 8u) {
                gen_audio_block(blk, samp, 0.0, 0.0, 120);
                CW_RxDspAnalyzeBlock(&dsp, blk);
                CW_DecFeedRxTone(&d, 100u, dsp.tone_snr_hdb, dsp.tone_at_pitch, t_ms);
                samp += CW_DSP_HOP_N;
                t_ms += 8u;
            }
            continue;
        }
        const uint8_t code = MORSE_Encode((uint8_t)msg[c]);
        const uint8_t len  = MORSE_CodeLen(code);
        for (int8_t bit = (int8_t)(len - 1u); bit >= 0; bit--) {
            const uint32_t dur = ((code >> bit) & 1u) ? (3u * dit_ms) : dit_ms;
            for (uint32_t el = 0u; el < dur; el += 8u) {
                gen_audio_block(blk, samp, 700.0, 420.0, 120);
                CW_RxDspAnalyzeBlock(&dsp, blk);
                CW_DecFeedRxTone(&d, 155u, dsp.tone_snr_hdb, dsp.tone_at_pitch, t_ms);
                samp += CW_DSP_HOP_N;
                t_ms += 8u;
            }
            for (uint32_t el = 0u; el < dit_ms; el += 8u) {
                gen_audio_block(blk, samp, 0.0, 0.0, 120);
                CW_RxDspAnalyzeBlock(&dsp, blk);
                CW_DecFeedRxTone(&d, 100u, dsp.tone_snr_hdb, dsp.tone_at_pitch, t_ms);
                samp += CW_DSP_HOP_N;
                t_ms += 8u;
            }
        }
        for (uint32_t el = 0u; el < dit_ms * 2u; el += 8u) {
            gen_audio_block(blk, samp, 0.0, 0.0, 120);
            CW_RxDspAnalyzeBlock(&dsp, blk);
            CW_DecFeedRxTone(&d, 100u, dsp.tone_snr_hdb, dsp.tone_at_pitch, t_ms);
            samp += CW_DSP_HOP_N;
            t_ms += 8u;
        }
    }
    for (uint32_t el = 0u; el < dit_ms * 8u; el += 8u) {
        gen_audio_block(blk, samp, 0.0, 0.0, 120);
        CW_RxDspAnalyzeBlock(&dsp, blk);
        CW_DecFeedRxTone(&d, 100u, dsp.tone_snr_hdb, dsp.tone_at_pitch, t_ms);
        samp += CW_DSP_HOP_N;
        t_ms += 8u;
    }
    assert(strstr(d.rx_text, "CQ DE DL1CW") != NULL);
}

static void test_chatter_latency_and_drip_blit(void)
{
    printf("[17/17] Testing Opening Chatter Guard, Gap Latency & Non-Blocking LCD Drip-Blit...\n");
    cwk_cfg_t cfg;
    cwk_state_t k;
    cwk_event_t ev;

    /* 1. Iambic B 10 ms opening chatter guard rejects recoil bounce after DIT release
     *    in the second half of mark (previously latched spurious extra DIT!). */
    CWK_DefaultCfg(&cfg);
    cfg.mode = CWK_IAMBIC_B;
    cfg.wpm  = 20u; /* 1 dit = 60 ms = 60000 us */
    CWK_Init(&k, &cfg);
    assert(CWK_Step(&k, true,  false, false, 0u,      0u,  &ev) == true);  /* DIT starts */
    assert(CWK_Step(&k, false, false, false, 35000u,  35u, &ev) == true);  /* released at 35 ms */
    assert(CWK_Step(&k, true,  false, false, 41000u,  41u, &ev) == true);  /* 6 ms bounce (< 10 ms!) */
    assert(CWK_Step(&k, false, false, false, 44000u,  44u, &ev) == true);  /* bounce ends */
    assert(CWK_Step(&k, false, false, false, 60000u,  60u, &ev) == false); /* DIT ends -> GAP */
    assert(ev.type == CWK_EV_DIT);
    assert(CWK_Step(&k, false, false, false, 120000u, 120u, &ev) == false);/* NO extra DIT! */
    assert(CWK_IsIdle(&k));

    /* 2. 32-bit now_us wraparound / high-bit (0xFFFFFFF0 -> 0x00005000) does NOT break
     *    chatter_active! Deliberate tap 15 ms after release still latches cleanly. */
    CWK_Init(&k, &cfg);
    const uint32_t t0 = 0xFFFF8000u; /* wraps across 0xFFFFFFFF during DIT mark */
    assert(CWK_Step(&k, true,  false, false, t0,          0u,  &ev) == true);
    assert(CWK_Step(&k, false, false, false, t0 + 20000u, 20u, &ev) == true);
    assert(CWK_Step(&k, true,  false, false, t0 + 35000u, 35u, &ev) == true); /* 15 ms later -> valid! */
    assert(CWK_Step(&k, false, false, false, t0 + 42000u, 42u, &ev) == true);
    assert(CWK_Step(&k, false, false, false, t0 + 60000u, 60u, &ev) == false);
    assert(CWK_Step(&k, false, false, false, t0 + 120000u, 120u, &ev) == true); /* 2nd DIT fires! */
    assert(k.cur_elem == 1u);

    /* 3. Gap latency_eighths = 4 (30 ms at 20 WPM):
     *    (a) Same-paddle tap at 12 ms into gap (< 30 ms) is blanked (no extra DIT);
     *    (b) Same-paddle tap at 35 ms into gap (>= 30 ms) latches cleanly;
     *    (c) Fresh opposite-paddle tap at 10 ms into gap STILL latches immediately! */
    CWK_DefaultCfg(&cfg);
    cfg.mode            = CWK_IAMBIC_B;
    cfg.wpm             = 20u;
    cfg.latency_eighths = 4u; /* 30 ms gap blanking */
    CWK_Init(&k, &cfg);
    assert(CWK_Step(&k, true,  false, false, 0u,      0u,  &ev) == true);
    assert(CWK_Step(&k, false, false, false, 20000u,  20u, &ev) == true);
    assert(CWK_Step(&k, false, false, false, 60000u,  60u, &ev) == false); /* enter GAP */
    /* (a) Early same-paddle tap at 12 ms into gap -> blanked! */
    assert(CWK_Step(&k, true,  false, false, 72000u,  72u, &ev) == false);
    assert(CWK_Step(&k, false, false, false, 76000u,  76u, &ev) == false);
    assert(CWK_Step(&k, false, false, false, 120000u, 120u, &ev) == false);
    assert(CWK_IsIdle(&k));

    /* (b) Same-paddle tap at 35 ms into gap (>= 30 ms) -> latches 2nd DIT! */
    CWK_Init(&k, &cfg);
    assert(CWK_Step(&k, true,  false, false, 0u,      0u,  &ev) == true);
    assert(CWK_Step(&k, false, false, false, 20000u,  20u, &ev) == true);
    assert(CWK_Step(&k, false, false, false, 60000u,  60u, &ev) == false);
    assert(CWK_Step(&k, true,  false, false, 95000u,  95u, &ev) == false);
    assert(CWK_Step(&k, false, false, false, 100000u, 100u, &ev) == false);
    assert(CWK_Step(&k, false, false, false, 120000u, 120u, &ev) == true);
    assert(k.cur_elem == 1u);

    /* (c) Fresh opposite-paddle tap at 10 ms into gap -> latches DAH immediately! */
    CWK_Init(&k, &cfg);
    assert(CWK_Step(&k, true,  false, false, 0u,      0u,  &ev) == true);
    assert(CWK_Step(&k, false, false, false, 20000u,  20u, &ev) == true);
    assert(CWK_Step(&k, false, false, false, 60000u,  60u, &ev) == false);
    assert(CWK_Step(&k, false, true,  false, 70000u,  70u, &ev) == false);
    assert(CWK_Step(&k, false, false, false, 75000u,  75u, &ev) == false);
    assert(CWK_Step(&k, false, false, false, 120000u, 120u, &ev) == true);
    assert(k.cur_elem == 2u);

    /* 4. Unified opening chatter guard blocks DAH opp_now bounce past curtis_dit_us
     *    (prevents phantom DAH during DIT mark after DAH release!), and allows a
     *    genuinely held re-press to engage cleanly once 10 ms expires. */
    CWK_DefaultCfg(&cfg);
    cfg.mode           = CWK_IAMBIC_B;
    cfg.wpm            = 20u; /* dit = 60 ms, curtis_dit = 24 ms */
    cfg.curtis_dit_pct = 40u;
    CWK_Init(&k, &cfg);
    assert(CWK_Step(&k, true,  true,  false, 0u,      0u,  &ev) == true);  /* DIT starts w/ DAH held */
    assert(CWK_Step(&k, true,  false, false, 18000u,  18u, &ev) == true);  /* DAH released at 18 ms (< 24 ms) */
    assert(CWK_Step(&k, true,  true,  false, 25000u,  25u, &ev) == true);  /* DAH bounces at 25 ms (>= 24 ms, < 10 ms guard!) */
    assert(CWK_Step(&k, false, false, false, 27000u,  27u, &ev) == true);  /* bounce ends */
    assert(CWK_Step(&k, false, false, false, 60000u,  60u, &ev) == false); /* DIT ends -> GAP */
    assert(CWK_Step(&k, false, false, false, 120000u, 120u, &ev) == false);/* NO phantom DAH! */
    assert(CWK_IsIdle(&k));

    /* 5. Enhanced Curtis B overlapping short roll for 'A' (.-) where DAH was NOT
     *    held at DIT start (!opp_held_start): latches DAH cleanly even if both
     *    levers lift before 40%! */
    CWK_Init(&k, &cfg);
    assert(CWK_Step(&k, true,  false, false, 0u,      0u,  &ev) == true);  /* DIT from rest */
    assert(CWK_Step(&k, true,  true,  false, 12000u,  12u, &ev) == true);  /* roll onto DAH while DIT still held */
    assert(CWK_Step(&k, false, false, false, 20000u,  20u, &ev) == true);  /* release both at 33% (< 40%) */
    assert(CWK_Step(&k, false, false, false, 60000u,  60u, &ev) == false); /* DIT ends */
    assert(CWK_Step(&k, false, false, false, 120000u, 120u, &ev) == true); /* DAH MUST fire ('A')! */
    assert(k.cur_elem == 2u);

    /* 6. Non-blocking 1-line LCD drip-blit transfers status + all 7 lines cleanly. */
    gSimStatusBlits = 0u;
    memset(gSimLineBlits, 0, sizeof(gSimLineBlits));
    GUI_SelectNextDisplay(DISPLAY_MAIN);
    UI_RenderToBuffer();
    assert(gSimStatusBlits == 0u); /* RenderToBuffer must do ZERO SPI blits */
    uint8_t mask = 0xFFu;
    uint8_t steps = 0u;
    while (UI_BlitNextLine(&mask))
        steps++;
    assert(steps == 8u && mask == 0u);
    assert(gSimStatusBlits == 1u);
    for (uint8_t l = 0u; l < 7u; l++)
        assert(gSimLineBlits[l] == 1u);
    assert(!UI_BlitNextLine(&mask));
}

/* ---- Learning upgrade: storage, scoring, Today session, QSO copy check --- */
static uint32_t fnv(const uint8_t *p, uint32_t n)
{
    uint32_t h = 2166136261u;
    while (n--) h = (h ^ *p++) * 16777619u;
    return h;
}

static void test_learn_storage_keeps_v1(void)
{
    printf("[18/22] Testing v1.0.0 Records Stay Untouched & Learning Record...\n");
    SIM_FlashReset();
    CW_StoreInit();
    gCwProg.lesson[0]     = 17u;
    gCwProg.total_prompts = 690u;
    gCwProg.win           = 0x3FFFFFFFFFFFFull;
    gCwProg.win_n         = 50u;
    assert(CW_StoreSaveProgress());
    memset(&gSimFlash[0x4000], 0xFF, 0x4000u); /* as left by v1.0.0: no learning record */

    /* First start on a v1.0.0 bank: every v1 byte in flash and RAM stays the same */
    const uint32_t v1 = fnv(&gSimFlash[0xB000], 0x5000u);
    const cw_progress_t before = gCwProg;
    CW_StoreInit();
    assert(memcmp(&before, &gCwProg, sizeof(before)) == 0);
    assert(fnv(&gSimFlash[0xB000], 0x5000u) == v1);
    assert(gCwLearnCfg.listen_check == 1u && gCwLearnCfg.auto_pace == 1u && gCwLearnCfg.qso_text == 0u);

    /* Learning data survives a restart, and saving it leaves the v1 sectors alone */
    gCwLearn.rt20[3] = 42u;
    gCwLearnCfg.listen_check = 0u;
    assert(CW_StoreSaveLearn() && CW_StoreSaveLearnCfg());
    assert(fnv(&gSimFlash[0xB000], 0x5000u) == v1);
    CW_StoreInit();
    assert(gCwLearn.rt20[3] == 42u && gCwLearnCfg.listen_check == 0u);

    /* A torn write falls back to the older copy */
    gCwLearn.rt20[3] = 50u;
    assert(CW_StoreSaveLearn());
    gCwLearn.rt20[3] = 60u;
    assert(CW_StoreSaveLearn());
    gSimFlash[0x4000u + 40u] ^= 0x5Au;
    CW_StoreInit();
    assert(gCwLearn.rt20[3] == 50u || gCwLearn.rt20[3] == 60u);

    /* Progress wiped by v1.0.0 (which can't see the learning record) wipes it here too */
    gCwLearn.rt20[3] = 42u;
    assert(CW_StoreSaveLearn());
    CW_StoreDefaultProgress(&gCwProg);
    assert(CW_StoreSaveProgress());
    CW_StoreInit();
    assert(gCwLearn.rt20[3] == 0u);

    /* Guest mode writes nothing */
    gCwCfg.train.save_progress = 0u;
    const uint32_t all = fnv(gSimFlash, 65536u);
    assert(CW_StoreSaveLearn() && CW_StoreSaveProgress());
    assert(fnv(gSimFlash, 65536u) == all);
}

static void wait_think(uint32_t *t)
{
    uint32_t guard = 0u;
    while (gTrainer.state != MT_ST_THINK && gTrainer.state != MT_ST_SUMMARY && guard++ < 3000u)
        advance_ms(&gTrainer, t, 20u);
    assert(gTrainer.state == MT_ST_THINK || gTrainer.state == MT_ST_SUMMARY);
}

static void key_prompt(uint32_t *t, uint8_t swap_sym, uint8_t swap_to)
{
    const uint8_t n = gTrainer.prompt_len;
    uint8_t p[MT_PROMPT_MAX];
    memcpy(p, gTrainer.prompt, n);
    for (uint8_t i = 0u; i < n; i++) {
        if (p[i] == ' ') continue;
        key_symbol(&gTrainer, (p[i] == swap_sym) ? swap_to : p[i], t, false);
        advance_ms(&gTrainer, t, 170u);
    }
}

static void test_scoring_rules(void)
{
    printf("[19/22] Testing Sight Drill, Per-Course & Per-Character Scoring...\n");
    SIM_FlashReset();
    CW_StoreInit();
    gCwCfg.train.course       = CW_COURSE_M32;
    gCwCfg.train.confirm_tone = 0u;
    gCwCfg.train.echo_wait_ds = 10u;
    const uint8_t ki = (uint8_t)MORSE_Index('K');

    /* 1. Sending what is on the screen never counts as copying */
    uint32_t t = 100u;
    MT_Start(&gTrainer, MT_MODE_KOCH_ECHO, 0x11u, t);
    MT_ActionStartOrPause(&gTrainer, t);
    wait_think(&t);
    gTrainer.sight_drill = true;
    gTrainer.prompt[0] = 'K';
    gTrainer.prompt_len = 1u;
    const uint8_t w0 = gTrainer.weight[1];
    key_symbol(&gTrainer, 'K', &t, false);
    advance_ms(&gTrainer, &t, 1200u);
    assert(gTrainer.verdict == MT_VERDICT_RIGHT);
    assert(gCwProg.tries[ki] == 0u && gCwProg.total_prompts == 0u && gCwProg.win_n == 0u);
    assert(gTrainer.weight[1] == w0);
    MT_Stop(&gTrainer, t);

    /* 2. A shown echo prompt doesn't fill the lesson score either; sound only does */
    for (uint8_t mode = EPROMPT_SOUND; mode <= EPROMPT_BOTH; mode++) {
        gCwCfg.train.echo_prompt = mode;
        gCwProg.win_n = 0u;
        MT_Start(&gTrainer, MT_MODE_KOCH_ECHO, 0x12u + mode, t);
        MT_ActionStartOrPause(&gTrainer, t);
        wait_think(&t);
        key_prompt(&t, 0u, 0u);
        advance_ms(&gTrainer, &t, 1200u);
        assert((gCwProg.win_n > 0u) == (mode == EPROMPT_SOUND));
        MT_Stop(&gTrainer, t);
    }
    gCwCfg.train.echo_prompt = EPROMPT_SOUND;

    /* 3. Each course has its own score: a pass in one can't unlock another */
    SIM_FlashReset();
    CW_StoreInit();
    gCwProg.lesson[CW_COURSE_M32] = 5u;
    gCwProg.win_n = 50u;    gCwProg.win = 0x3FFFFFFFFFFFFull;
    gCwProg.newest_n = 20u; gCwProg.newest_win = 0xFFFFFu;
    assert(MT_IsPassing(true));
    gCwCfg.train.course = CW_COURSE_LCWO;
    CW_StoreSelectCourse(CW_COURSE_LCWO);
    assert(!MT_IsPassing(true) && gCwProg.win_n == 0u);
    assert(CW_StoreSaveSettings() && CW_StoreSaveProgress() && CW_StoreSaveLearn());
    CW_StoreInit();
    assert(gCwCfg.train.course == CW_COURSE_LCWO && gCwProg.win_n == 0u);
    gCwCfg.train.course = CW_COURSE_M32;
    CW_StoreSelectCourse(CW_COURSE_M32);
    assert(MT_IsPassing(true) && gCwProg.win == 0x3FFFFFFFFFFFFull);
    assert(gCwProg.lesson[CW_COURSE_M32] == 5u);

    /* 4. One character that keeps failing blocks the pass, until it is copied again */
    gCwLearn.recent_n[ki] = 6u;
    gCwLearn.recent[ki]   = 0u;
    assert(!MT_IsPassing(true) && MT_GetBlockingSym() == 'K');
    gCwLearn.recent_n[ki] = 8u;
    gCwLearn.recent[ki]   = 0x3Fu; /* 6 of 8 */
    assert(MT_IsPassing(true) && MT_GetBlockingSym() == 0u);

    /* 5. Lowering nothing: unlocked lessons stay as they were */
    assert(gCwProg.lesson[CW_COURSE_M32] == 5u);
}

typedef struct {
    uint32_t ms;
    uint16_t prompts, choices, words, tests, phrases;
    bool     seen[TB_DONE + 1];
} today_run_t;

/* Learner: reacts after react_ms and answers K instead of `miss` (0 = no mistakes) */
static today_run_t run_today(uint32_t seed, uint32_t react_ms, uint8_t miss, uint32_t *t)
{
    today_run_t r;
    memset(&r, 0, sizeof(r));
    const uint32_t t0 = *t;
    MT_Start(&gTrainer, MT_MODE_TODAY, seed, *t);
    for (uint32_t guard = 0u; guard < 2000u; guard++) {
        wait_think(t);
        if (gTrainer.state == MT_ST_SUMMARY) break;
        r.seen[gTrainer.t_block] = true;
        r.prompts++;
        if (gTrainer.t_block == TB_WORDS) r.words++;
        if (gTrainer.t_block == TB_TEST)  r.tests++;
        assert(!gTrainer.sight_drill);
        assert(gTrainer.reveal_prompt == (gTrainer.t_block == TB_INTRO || gTrainer.attempt > 0u) ||
               gTrainer.attempt > 0u); /* copying: the text is never on the screen first */
        for (uint8_t i = 0u; i < gTrainer.prompt_len; i++)
            if (gTrainer.prompt[i] == ' ') { r.phrases++; break; }
        advance_ms(&gTrainer, t, react_ms);
        if (gTrainer.choice) {
            r.choices++;
            uint8_t idx = 9u;
            for (uint8_t k = 0u; k < 4u; k++) {
                for (uint8_t j = 0u; j < k; j++) assert(gTrainer.ch_opt[j] != gTrainer.ch_opt[k]);
                if (gTrainer.ch_opt[k] == gTrainer.prompt[0]) idx = k;
            }
            assert(idx < 4u);
            if (gTrainer.prompt[0] == miss) idx = (uint8_t)((idx + 1u) & 3u);
            MT_ActionChoose(&gTrainer, idx, *t);
            assert(gTrainer.state == MT_ST_FEEDBACK);
        } else {
            key_prompt(t, miss, 'K');
        }
        uint32_t g2 = 0u;
        while ((gTrainer.state == MT_ST_THINK || gTrainer.state == MT_ST_ANSWER) && g2++ < 2000u)
            advance_ms(&gTrainer, t, 20u);
    }
    assert(gTrainer.state == MT_ST_SUMMARY);
    r.ms = *t - t0;
    return r;
}

static void today_setup(uint8_t lesson)
{
    SIM_FlashReset();
    CW_StoreInit();
    gCwCfg.train.course       = CW_COURSE_M32;
    gCwCfg.train.confirm_tone = 0u;
    gCwCfg.train.listen_wpm   = 20u;
    gCwCfg.train.pace_wpm     = 10u;
    gCwCfg.train.key_wpm      = 16u;
    gCwProg.lesson[0]         = lesson;
    uint8_t syms[MORSE_SYMBOLS], lmin, lmax;
    uint64_t sm;
    (void)CW_CorporaLoadCourse(0u, 0u, gCwProg.custom_course, gCwProg.custom_len, syms, &lmin, &lmax, &sm);
    for (uint8_t i = 0u; i < lesson; i++) {
        gCwProg.tries[MORSE_Index(syms[i])] = 100u;
        gCwProg.right[MORSE_Index(syms[i])] = 80u;
    }
}

static void test_today_session(void)
{
    printf("[20/22] Testing Today Session, Recognition Time, Mix-Ups & Listening Checks...\n");
    uint32_t t = 1000u;

    /* 1. A learner who knows the characters: all blocks, new characters, a chart entry */
    today_setup(5u);
    today_run_t r = run_today(0xBEEFu, 400u, 0u, &t);
    printf("        good learner: %lu s, %u prompts, %u listening checks, L5 -> L%u, pace 10 -> %u\n",
           (unsigned long)(r.ms / 1000u), r.prompts, r.choices, gCwProg.lesson[0], gCwCfg.train.pace_wpm);
    assert(r.ms > 6u * 60000u && r.ms < 11u * 60000u);
    assert(r.seen[TB_REVIEW] && r.seen[TB_LESSON] && r.seen[TB_WORDS] && r.seen[TB_TEST]);
    assert(!r.seen[TB_MIX]);
    assert(r.choices > 0u && r.words > 0u && r.tests > 3u);
    assert(gCwProg.lesson[0] > 5u && r.seen[TB_INTRO]);
    assert(gCwLearn.today_serial == 1u && gCwLearn.hist_n == 1u);
    assert(gCwLearn.hist[0].acc_pct == 100u && gCwLearn.hist[0].cpm > 0u);
    assert(gCwCfg.train.pace_wpm > 10u && gCwCfg.train.listen_wpm == 20u);
    assert(gTrainer.t_test_ok == gTrainer.t_test_all);
    const uint8_t rt = gCwLearn.rt20[MORSE_Index('M')];
    assert(rt >= 20u && rt <= 24u); /* 400 ms */
    MT_Stop(&gTrainer, t);

    /* everything is on flash */
    const uint16_t prompts = (uint16_t)gCwProg.total_prompts;
    const uint8_t  lesson  = gCwProg.lesson[0], pace = gCwCfg.train.pace_wpm;
    CW_StoreInit();
    assert(gCwProg.total_prompts == prompts && gCwProg.lesson[0] == lesson);
    assert(gCwCfg.train.pace_wpm == pace && gCwLearn.hist_n == 1u && gCwLearn.today_serial == 1u);

    /* 2. A learner who always hears S as K: stays on the lesson, the pair is remembered */
    today_setup(5u);
    gCwCfg.train.pace_wpm = 15u;
    r = run_today(0xF00Du, 1500u, 'S', &t);
    printf("        S-as-K learner: %lu s, lesson L%u, top mix-up %c/%c x%u, blocked by %c, pace 15 -> %u\n",
           (unsigned long)(r.ms / 1000u), gCwProg.lesson[0], gCwLearn.mix[0].exp, gCwLearn.mix[0].got,
           gCwLearn.mix[0].cnt, MT_GetBlockingSym(), gCwCfg.train.pace_wpm);
    assert(gCwProg.lesson[0] == 5u);
    assert(MT_GetBlockingSym() == 'S');
    bool pair = false;
    for (uint8_t i = 0u; i < CW_MIX_MAX; i++)
        if (gCwLearn.mix[i].cnt >= 2u && gCwLearn.mix[i].exp == 'S' && gCwLearn.mix[i].got == 'K') pair = true;
    assert(pair);
    MT_Stop(&gTrainer, t);

    /* the next session drills that pair and, once it is right, forgets it bit by bit */
    MT_Start(&gTrainer, MT_MODE_TODAY, 0x99u, t);
    bool drilled = false;
    uint8_t ns = 0u, nk = 0u;
    for (uint32_t g = 0u; g < 200u && gTrainer.t_block <= TB_MIX; g++) {
        wait_think(&t);
        if (gTrainer.t_block == TB_MIX && gTrainer.attempt == 0u) {
            drilled = true;
            if (gTrainer.prompt[0] == 'S') ns++;
            else { assert(gTrainer.prompt[0] == 'K'); nk++; }
        }
        if (gTrainer.t_block > TB_MIX) break;
        if (gTrainer.choice) {
            for (uint8_t k = 0u; k < 4u; k++)
                if (gTrainer.ch_opt[k] == gTrainer.prompt[0]) { MT_ActionChoose(&gTrainer, k, t); break; }
        } else {
            key_prompt(&t, 0u, 0u);
        }
        while (gTrainer.state == MT_ST_THINK || gTrainer.state == MT_ST_ANSWER) advance_ms(&gTrainer, &t, 20u);
    }
    assert(drilled && ns == 3u && nk == 3u);
    MT_Stop(&gTrainer, t);

    /* 3. Nobody there: pauses, scores no more than two prompts, resumes on a paddle touch */
    today_setup(5u);
    gCwCfg.train.echo_retries = 3u;
    MT_Start(&gTrainer, MT_MODE_TODAY, 0x77u, t);
    for (uint32_t g = 0u; g < 60000u && gTrainer.state != MT_ST_PAUSED; g++) advance_ms(&gTrainer, &t, 20u);
    assert(gTrainer.state == MT_ST_PAUSED);
    assert(gCwProg.total_prompts <= 2u);
    const uint32_t blk = gTrainer.t_block_ms;
    advance_ms(&gTrainer, &t, 3600000u);
    assert(gTrainer.state == MT_ST_PAUSED && gCwProg.total_prompts <= 2u);
    t += 5u;
    MT_Step(&gTrainer, true, false, false, t * 1000u, t);
    advance_ms(&gTrainer, &t, 100u);
    assert(gTrainer.state == MT_ST_PLAY);
    assert(gTrainer.t_block_ms - blk >= 3600000u); /* the hour away is not session time */
    MT_Stop(&gTrainer, t);
    assert(gCwLearn.today_serial == 0u); /* too short to count */

    /* 4. Off switch: no listening checks at all */
    today_setup(8u);
    gCwLearnCfg.listen_check = 0u;
    gCwLearnCfg.auto_pace    = 0u;
    r = run_today(0x5555u, 300u, 0u, &t);
    assert(r.choices == 0u && gCwCfg.train.pace_wpm == 10u);
    MT_Stop(&gTrainer, t);

    /* 5. Every lesson size runs through: smallest, typical, whole alphabet */
    static const uint8_t kLes[4] = { 2u, 12u, 26u, 51u };
    for (uint8_t i = 0u; i < 4u; i++) {
        today_setup(kLes[i]);
        r = run_today(0x1000u + i, 300u, 0u, &t);
        printf("        lesson %u: %lu s, %u prompts, %u phrases\n", kLes[i],
               (unsigned long)(r.ms / 1000u), r.prompts, r.phrases);
        assert(r.ms < 12u * 60000u && gCwLearn.hist_n == 1u);
        if (kLes[i] >= 26u) assert(r.phrases > 0u);
        MT_Stop(&gTrainer, t);
    }

    /* 6. The chart ring keeps working past its size and past the counter wrap */
    gCwLearn.hist_n = 0xFFFEu;
    for (uint8_t i = 0u; i < 3u; i++) {
        r = run_today(0x2000u + i, 300u, 0u, &t);
        MT_Stop(&gTrainer, t);
        assert(gCwLearn.hist_n >= CW_HIST_MAX);
        assert(gCwLearn.hist[(uint16_t)(gCwLearn.hist_n - 1u) % CW_HIST_MAX].acc_pct == 100u);
    }
}

/* One wrong first try of symbol si in the Koch echo trainer */
static void learn_probe_wrong(uint8_t si, uint32_t *t)
{
    MT_Start(&gTrainer, MT_MODE_KOCH_ECHO, 0x21u, *t);
    MT_ActionStartOrPause(&gTrainer, *t);
    wait_think(t);
    gTrainer.prompt[0]  = MORSE_SymAt(si);
    gTrainer.prompt_len = 1u;
    key_symbol(&gTrainer, 'E', t, false);
    advance_ms(&gTrainer, t, 3000u);
    MT_Stop(&gTrainer, *t);
}

static void test_review_spacing(void)
{
    printf("[21/22] Testing Session-Based Review Spacing...\n");
    uint32_t t = 1000u;
    today_setup(12u);
    const uint8_t mi = (uint8_t)MORSE_Index('M');
    uint8_t reviewed[8] = { 0 };
    /* Answer everything right for 8 sessions; look only at the review block */
    for (uint8_t ses = 0u; ses < 8u; ses++) {
        MT_Start(&gTrainer, MT_MODE_TODAY, 0x300u + ses, t);
        while (gTrainer.t_block == TB_REVIEW) {
            wait_think(&t);
            if (gTrainer.t_block != TB_REVIEW) break;
            reviewed[ses]++;
            if (gTrainer.choice) {
                for (uint8_t k = 0u; k < 4u; k++)
                    if (gTrainer.ch_opt[k] == gTrainer.prompt[0]) { MT_ActionChoose(&gTrainer, k, t); break; }
            } else {
                key_prompt(&t, 0u, 0u);
            }
            while (gTrainer.state == MT_ST_THINK || gTrainer.state == MT_ST_ANSWER) advance_ms(&gTrainer, &t, 20u);
        }
        MT_Stop(&gTrainer, t);
        if (!gTrainer.t_counted) gCwLearn.today_serial++; /* the rest of the session */
    }
    printf("        characters reviewed per session:");
    for (uint8_t i = 0u; i < 8u; i++) printf(" %u", reviewed[i]);
    printf("\n");
    /* right every time: due again after 1, 2 and 4 sessions, nothing in between */
    static const uint8_t kDue[8] = { 12u, 12u, 0u, 12u, 0u, 0u, 0u, 12u };
    assert(memcmp(reviewed, kDue, sizeof(kDue)) == 0);
    assert(gCwLearn.box[mi] == 3u);
    MT_Start(&gTrainer, MT_MODE_TODAY, 0x400u, t);
    MT_Stop(&gTrainer, t);
    learn_probe_wrong(mi, &t);
    assert(gCwLearn.box[mi] == 0u); /* one mistake: back to every session */
}

static void say(qso_bot_t *q, const char *txt, uint32_t *t)
{
    for (size_t i = 0u; txt[i]; i++) {
        if (txt[i] == ' ') QSO_OnUserWordGap(q, *t);
        else               QSO_OnUserSym(q, (uint8_t)txt[i], *t);
        *t += 60u;
    }
    *t += 2700u;
    QSO_Step(q, *t, false);
}

static void hear(qso_bot_t *q, uint32_t *t)
{
    for (uint32_t g = 0u; g < 20000u && MPLAY_IsBusy(&q->player); g++) { *t += 20u; QSO_Step(q, *t, false); }
    *t += 20u;
    QSO_Step(q, *t, false);
}

static void test_qso_copy_check(void)
{
    printf("[22/22] Testing QSO Bot Copy Check, Hidden Text & Own Speed...\n");
    SIM_FlashReset();
    CW_StoreInit();
    strcpy(gCwCfg.my_call, "DL1CW");
    gCwCfg.train.listen_wpm = 20u;
    gCwCfg.train.pace_wpm   = 10u;

    qso_bot_t q;
    uint32_t t = 0u;
    char tmp[48];
    QSO_Start(&q, QSO_STYLE_STANDARD, QSO_DIFF_EASY, 0x1234u, t);
    assert(q.bot_wpm == 20u && q.bot_pace == 10u && !q.show_text);

    /* Calling CQ yourself also leads to name, place and report */
    say(&q, "CQ CQ DE DL1CW K", &t);
    hear(&q, &t);
    assert(q.stage == QSO_ST_WAIT_CALL && !q.call_known);
    assert(strstr(q.hint_msg, q.bot_call) == NULL);
    sprintf(tmp, "%s DE DL1CW", q.bot_call);
    say(&q, tmp, &t);
    assert(q.stage == QSO_ST_BOT_EXCH1 && q.call_known);
    assert(strstr(q.last_bot_tx, q.bot_name) && strstr(q.last_bot_tx, q.bot_qth) && strstr(q.last_bot_tx, q.bot_rst));
    hear(&q, &t);
    assert(q.stage == QSO_ST_ASK && q.ask_idx == 0u);

    /* "?" repeats just that piece and is not an answer */
    say(&q, "?", &t);
    assert(q.ask_cnt == 0u && strstr(q.last_bot_tx, q.bot_name) && !strstr(q.last_bot_tx, q.bot_qth));
    hear(&q, &t);
    assert(q.stage == QSO_ST_ASK);

    sprintf(tmp, "NAME %s", q.bot_name);
    say(&q, tmp, &t);
    assert(q.ask_idx == 1u && q.ask_ok == 1u && q.ask_cnt == 1u);

    /* wrong place: heard again, second try moves on but the first one is what counts */
    say(&q, "XX", &t);
    assert(q.ask_idx == 1u && q.ask_try == 1u);
    hear(&q, &t);
    say(&q, q.bot_qth, &t);
    assert(q.ask_idx == 2u && q.ask_ok == 1u && q.ask_cnt == 2u);

    /* report with cut numbers */
    sprintf(tmp, "5%cN", q.bot_rst[1] == '9' ? 'N' : q.bot_rst[1]);
    say(&q, tmp, &t);
    assert(q.stage == QSO_ST_WAIT_EXCH1 && q.ask_ok == 2u && q.ask_cnt == 3u);
    assert(gCwLearn.qso_asked == 3u && gCwLearn.qso_right == 2u);

    say(&q, "R TNX UR 599 NAME CEM", &t);
    assert(q.stage == QSO_ST_BOT_EXCH2);
    hear(&q, &t);
    say(&q, "FB 73", &t);
    hear(&q, &t);
    assert(q.stage == QSO_ST_DONE && gCwProg.qso_completed == 1u);
    assert(strcmp(q.hint_msg, "COPIED 2 OF 3") == 0);

    /* Spacing slips and one wrong letter in a long word are not copying mistakes */
    q.stage = QSO_ST_ASK; q.ask_idx = 1u; q.ask_try = 0u;
    strcpy(q.bot_qth, "ZURICH");
    static const struct { const char *s; bool ok; } kC[] = {
        { "ZU RICH", true }, { "ZURIH", true }, { "ZURIKH", true }, { "ZURICCH", true },
        { "ZUICK", false }, { "BERN", false }, { "Z", false }, { "HCIRUZ", false },
    };
    for (uint8_t i = 0u; i < sizeof(kC) / sizeof(kC[0]); i++) {
        q.ask_idx = 1u; q.ask_try = 1u; q.stage = QSO_ST_ASK;
        say(&q, kC[i].s, &t);
        if ((strncmp(q.hint_msg, "RIGHT", 5u) == 0) != kC[i].ok) {
            printf("answer %s judged wrongly (%s)\n", kC[i].s, q.hint_msg);
            assert(0);
        }
    }
    /* Short names must match exactly */
    strcpy(q.bot_name, "HANS");
    q.ask_idx = 0u; q.ask_try = 1u; q.stage = QSO_ST_ASK;
    say(&q, "HANK", &t);
    assert(strncmp(q.hint_msg, "IT WAS", 6u) == 0);
    QSO_Stop(&q);

    /* Longest place and name fit the text fields */
    for (uint32_t seed = 1u; seed < 400u; seed++) {
        QSO_Start(&q, QSO_STYLE_STANDARD, QSO_DIFF_FAST, seed * 2654435761u, t);
        char m[96];
        const int n = snprintf(m, sizeof(m), "%s DE %s R GM UR %s NAME %s QTH %s <KN>", "OE1XXX/P",
                               q.bot_call, q.bot_rst, q.bot_name, q.bot_qth);
        assert(n > 0 && n < 64);
        assert(6u + strlen(q.bot_name) + 7u < sizeof(q.hint_msg));
    }
}

int main(void)
{
    test_morse_tables();
    test_keyer_all_5_modes();
    test_decoder();
    test_corpora();
    test_storage_ab_atomic();
    test_trainer_echo_join_and_progression();
    test_qso_bot();
    test_menu_navigation();
    test_debouncer_and_latched_closures();
    test_err_delete_all_command();
    test_guided_explore_and_persistence();
    test_smart_coach_recommendations();
    test_audio_synth_clickfree();
    test_pro_iambic_b_and_clock_lock();
    test_rx_goertzel_dsp_and_zerobeat();
    test_noise_proof_rx_decoder();
    test_chatter_latency_and_drip_blit();
    test_learn_storage_keeps_v1();
    test_scoring_rules();
    test_today_session();
    test_review_spacing();
    test_qso_copy_check();
    printf("\nALL 22 UNIT TEST SUITES PASSED!\n");
    return 0;
}
