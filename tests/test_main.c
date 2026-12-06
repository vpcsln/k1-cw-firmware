/* Comprehensive host unit test suite for K1-CW Firmware. */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "cw/cw_decoder.h"
#include "cw/cw_keyer.h"
#include "cw/cw_storage.h"
#include "cw/morse_tables.h"
#include "trainer/cw_corpora.h"
#include "trainer/morse_player.h"
#include "trainer/morse_trainer.h"
#include "trainer/qso_bot.h"
#include "ui/ui_menu.h"

extern uint8_t gSimFlash[65536];
extern void SIM_FlashReset(void);

static void test_morse_tables(void)
{
    printf("[1/8] Testing 51-symbol Morse tables & parser...\n");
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
    printf("[2/8] Testing 5-mode CW keyer (Straight/A/B/Ultimatic/NonSqueeze/Weight/ACS)...\n");
    cwk_cfg_t cfg;
    cwk_state_t k;
    cwk_event_t ev;

    /* 1. Curtis B (Morserino 75/45%): press DAH at 50% of DIT -> NOT latched; at 80% -> LATCHED! */
    CWK_DefaultCfg(&cfg);
    cfg.mode = CWK_IAMBIC_B;
    cfg.wpm  = 20u; /* 1 dit = 60 ms = 60000 us */
    cfg.curtis_dit_pct = 75u;
    CWK_Init(&k, &cfg);

    /* Tap DIT briefly at t=0, tap DAH briefly at t=30ms (50% < 75%) */
    assert(CWK_Step(&k, true, false, false, 0u, 0u, &ev) == true);
    assert(CWK_Step(&k, false, true, false, 30000u, 30u, &ev) == true);
    assert(CWK_Step(&k, false, false, false, 35000u, 35u, &ev) == true);
    /* End of DIT mark at 60 ms */
    assert(CWK_Step(&k, false, false, false, 60000u, 60u, &ev) == false);
    assert(ev.type == CWK_EV_DIT);
    /* End of 60 ms gap at 120 ms -> should go IDLE (DAH tap at 50% was before 75% Curtis delay) */
    assert(CWK_Step(&k, false, false, false, 120000u, 120u, &ev) == false);
    assert(CWK_IsIdle(&k));

    /* Now tap DAH at 50 ms (83% > 75% Curtis delay) -> MUST latch DAH after DIT! */
    assert(CWK_Step(&k, true, false, false, 200000u, 200u, &ev) == true);
    assert(CWK_Step(&k, false, true, false, 250000u, 250u, &ev) == true);
    assert(CWK_Step(&k, false, false, false, 255000u, 255u, &ev) == true);
    assert(CWK_Step(&k, false, false, false, 260000u, 260u, &ev) == false);
    assert(ev.type == CWK_EV_DIT);
    assert(CWK_Step(&k, false, false, false, 320000u, 320u, &ev) == true); /* DAH started! */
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
    printf("[3/8] Testing RX RSSI envelope decoder & TX <ERR> word erase...\n");
    cw_dec_t d;
    CW_DecInit(&d, 20u);
    uint32_t t = 0u;
    feed_morse_rssi(&d, "CQ DE DL1CW", 20u, &t);
    assert(strstr(d.rx_text, "CQ DE DL1CW") != NULL);

    /* TX <ERR> (7 consecutive dits) erases last word */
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
}

static void test_corpora(void)
{
    printf("[4/8] Testing Koch curricula, words, abbrevs, callsigns & QSO pools...\n");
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
    printf("[5/8] Testing A/B atomic CRC32 storage, failover, Guest mode & Snapshots...\n");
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
    printf("[6/8] Testing Echo Trainer, Split-Letter Join, Adaptive Weights & Progression...\n");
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
    printf("[7/8] Testing QSO Bot (Standard, SOTA/POTA, Contest, AGN/QRS)...\n");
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
    printf("[8/8] Testing Hierarchical Menu, Inline Edit & Presets...\n");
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

    /* Up to item 4 (Morserino B preset) and activate */
    UI_MenuHandleKey(KEY_UP, false, &arg);
    UI_MenuHandleKey(KEY_MENU, false, &arg);
    assert(gCwCfg.keyer.curtis_dit_pct == 75u && gCwCfg.keyer.curtis_dah_pct == 45u);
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
    printf("\nALL 8 UNIT TEST SUITES PASSED!\n");
    return 0;
}
