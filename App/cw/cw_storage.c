#include "cw/cw_storage.h"
#include "trainer/cw_corpora.h"

#include <string.h>

#include "driver/py25q16.h"
#include "misc.h"
#include "settings.h"

/* Per-bank tail in PY25Q16 (addresses < 0x010000 are shifted by active BankBase,
 * so Main's Bank 0 and Calibration at 0x010000 can NEVER be touched). */
#define STORE_CFG_ADDR_A    0x00B000u
#define STORE_CFG_ADDR_B    0x00C000u
#define STORE_PROG_ADDR_A   0x00D000u
#define STORE_PROG_ADDR_B   0x00E000u
#define STORE_FILE_ADDR     0x00F000u
/* Added after v1.0.0, which never touches these sectors */
#define STORE_LEARN_ADDR_A  0x004000u
#define STORE_LEARN_ADDR_B  0x005000u
#define STORE_LCFG_ADDR_A   0x006000u
#define STORE_LCFG_ADDR_B   0x007000u

#define STORE_MAGIC_CFG     0x5343314Bu /* "K1CS" */
#define STORE_MAGIC_PROG    0x5043314Bu /* "K1CP" */
#define STORE_MAGIC_FILE    0x4643314Bu /* "K1CF" */
#define STORE_MAGIC_LEARN   0x4C43314Bu /* "K1CL" */
#define STORE_MAGIC_LCFG    0x4F43314Bu /* "K1CO" */
#define STORE_VERSION       1u

typedef struct {
    uint32_t magic;
    uint16_t version;
    uint16_t length;
    uint32_t seq;
    uint32_t crc32;
} store_hdr_t;

_Static_assert(sizeof(store_hdr_t) + sizeof(cw_settings_t) <= 4096u, "cw_settings_t exceeds 4 KiB sector");
_Static_assert(sizeof(store_hdr_t) + sizeof(cw_progress_t) <= 4096u, "cw_progress_t exceeds 4 KiB sector");
_Static_assert(sizeof(store_hdr_t) + CW_FILE_MAX_BYTES <= 4096u,     "cw file buffer exceeds 4 KiB sector");
_Static_assert(sizeof(store_hdr_t) + sizeof(cw_learn_t) <= 4096u,    "cw_learn_t exceeds 4 KiB sector");
/* Frozen v1.0.0 layouts: changing either size loses progress on a downgrade. */
_Static_assert(sizeof(cw_settings_t) == 1340u, "v1 settings record layout must not change");
_Static_assert(sizeof(cw_progress_t) == 400u,  "v1 progress record layout must not change");

cw_settings_t gCwCfg;
cw_progress_t gCwProg;
cw_learn_t     gCwLearn;
cw_learn_cfg_t gCwLearnCfg;

char    gCwFileBuf[CW_FILE_BUF_SIZE];
bool    gCwFileBusy;
uint8_t gCwFileGen;

static uint32_t s_learn_seq = 0u;
static uint8_t  s_learn_copy = 0u;
static uint32_t s_lcfg_seq = 0u;
static uint8_t  s_lcfg_copy = 0u;
static uint32_t s_cfg_seq  = 0u;
static uint8_t  s_cfg_copy = 0u;
static uint32_t s_prog_seq = 0u;
static uint8_t  s_prog_copy = 0u;

static const uint16_t kBreakInMs[9] = {
    0u, 200u, 300u, 500u, 700u, 1000u, 1200u, 1500u, 2000u
};

static const uint32_t kSteps10Hz[CW_STEP_COUNT] = {
    1u,     /* 10 Hz  - ultra-fine CW zero-beat */
    2u,     /* 20 Hz  - smooth CW glide */
    5u,     /* 50 Hz  - default CW tuning step */
    10u,    /* 100 Hz - brisk CW band tuning */
    25u,    /* 250 Hz */
    50u,    /* 500 Hz */
    100u,   /* 1 kHz */
    250u,   /* 2.5 kHz */
    500u,   /* 5 kHz */
    1250u   /* 12.5 kHz */
};

uint16_t CW_GetBreakInMs(uint8_t idx)
{
    return kBreakInMs[(idx < 9u) ? idx : 3u];
}

uint32_t CW_GetStep10Hz(uint8_t idx)
{
    return kSteps10Hz[(idx < CW_STEP_COUNT) ? idx : 2u];
}

/* Standard IEEE 802.3 CRC-32 (bitwise: 0 B lookup table, works on ARM & host). */
uint32_t CW_Crc32(const void *data, uint32_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    uint32_t crc = 0xFFFFFFFFu;
    for (uint32_t i = 0u; i < len; i++) {
        crc ^= p[i];
        for (uint8_t b = 0u; b < 8u; b++)
            crc = (crc & 1u) ? ((crc >> 1) ^ 0xEDB88320u) : (crc >> 1);
    }
    return ~crc;
}

static void init_default_channels(cw_channel_t ch[CW_CHAN_COUNT])
{
    memset(ch, 0, sizeof(cw_channel_t) * CW_CHAN_COUNT);
    static const struct { uint32_t f; const char *name; } kPreset[] = {
        { 14405000u, "2M CW CALL" },
        { 14406000u, "2M CW QRP"  },
        { 14425000u, "2M CW TEST" },
        { 43205000u, "70CM CALL"  },
        { 43206000u, "70CM QRP"   },
        { 43225000u, "70CM TEST"  },
        {  5009000u, "6M CW CALL" },
        {  7020000u, "4M CW CALL" },
        {  2806000u, "10M QRP CW" },
        {  2802500u, "10M DX CW"  },
    };
    for (uint8_t i = 0u; i < ARRAY_SIZE(kPreset); i++) {
        ch[i].freq_10hz = kPreset[i].f;
        strncpy(ch[i].name, kPreset[i].name, sizeof(ch[i].name) - 1u);
        ch[i].power     = 0u; /* LOW1 */
        ch[i].squelch   = 0u;
    }
}

void CW_StoreDefaultSettings(cw_settings_t *cfg)
{
    memset(cfg, 0, sizeof(*cfg));
    cfg->freq_10hz      = 14405000u; /* 144.05000 MHz 2m CW calling */
    cfg->rit_10hz       = 0;
    cfg->rit_en         = 0u;
    cfg->step_idx       = 2u;        /* 50 Hz smooth CW default */
    cfg->power          = 0u;        /* LOW1 safe default */
    cfg->squelch        = 0u;        /* open CW monitor */
    cfg->agc_mode       = 0u;        /* AUTO */
    cfg->break_in_idx   = 3u;        /* 500 ms semi-QSK */
    cfg->tot_s          = 60u;
    cfg->tx_unlock      = 0u;
    cfg->xtal_cal       = 0;
    cfg->active_chan    = 0xFFu;
    strcpy(cfg->my_call, "N0CALL");

    CWK_DefaultCfg(&cfg->keyer);
    cfg->key_input      = 3u;        /* BOTH (3.5mm + SIDE1/2) */
    cfg->pitch_hz       = 700u;
    cfg->sidetone_vol   = 10u;
    cfg->tone_shift     = 1u;        /* +1/2 tone */
    cfg->serial_out     = 3u;        /* ALL */
    cfg->mem_repeat_s   = 0u;

    cfg->backlight_time = 12u;       /* 60 s */
    cfg->backlight_max  = 8u;
    cfg->backlight_min  = 1u;
    cfg->contrast       = 10u;
    cfg->invert         = 0u;
    cfg->battery_type   = BATTERY_TYPE_2500_MAH;

    /* Morserino-32 + Alt2 v9.00 defaults */
    cfg->train.course         = CW_COURSE_M32;
    cfg->train.licw_carousel  = 0u;
    cfg->train.source         = TSRC_RANDOM;
    cfg->train.rand_subset    = ROPT_ALL;
    cfg->train.rand_len       = 3u;
    cfg->train.max_word_len   = 0u;  /* Unlimited */
    cfg->train.max_abbr_len   = 0u;
    cfg->train.max_call_len   = 0u;
    cfg->train.call_region    = 0u;  /* All regions */
    cfg->train.listen_wpm     = 20u;
    cfg->train.pace_wpm       = 10u; /* Farnsworth 20/10 */
    cfg->train.key_wpm        = 18u;
    cfg->train.manual_spacing = 0u;  /* Farnsworth Eff WPM */
    cfg->train.ics_dits       = 3u;
    cfg->train.iws_dits       = 7u;
    cfg->train.echo_prompt    = EPROMPT_SOUND;
    cfg->train.echo_retries   = 3u;
    cfg->train.echo_think_s   = 5u;
    cfg->train.echo_wait_ds   = 25u; /* 2.5 s */
    cfg->train.echo_max_wpm   = 0u;
    cfg->train.confirm_tone   = 1u;
    cfg->train.adapt_speed    = 0u;
    cfg->train.weak_boost     = 1u;  /* Moderate */
    cfg->train.gen_display    = GDISP_WORD;
    cfg->train.word_doubler   = WDBL_OFF;
    cfg->train.auto_stop      = 0u;
    cfg->train.max_words      = 0u;
    cfg->train.session_min    = 5u;
    cfg->train.randomize_file = 0u;
    cfg->train.qso_style      = 0u;  /* Standard */
    cfg->train.qso_diff       = 1u;  /* Normal */
    cfg->train.save_progress  = 1u;

    /* 8 ready-to-use ham CW memories with {CALL} macro */
    strcpy(cfg->memories[0], "CQ CQ DE {CALL} {CALL} K");
    strcpy(cfg->memories[1], "{CALL}");
    strcpy(cfg->memories[2], "UR RST 599 599 <BK>");
    strcpy(cfg->memories[3], "TNX FER QSO 73 <SK>");
    strcpy(cfg->memories[4], "CQ SOTA DE {CALL} {CALL} K");
    strcpy(cfg->memories[5], "AGN? PSE RPT");
    strcpy(cfg->memories[6], "QTH? NAME?");
    strcpy(cfg->memories[7], "VVV TEST DE {CALL}");

    /* Default helpful snapshots */
    cfg->snapshots[0].valid = 1u;
    strcpy(cfg->snapshots[0].name, "KOCH 20/10");
    cfg->snapshots[0].keyer      = cfg->keyer;
    cfg->snapshots[0].pitch_hz   = 700u;
    cfg->snapshots[0].tone_shift = 1u;
    cfg->snapshots[0].train      = cfg->train;

    cfg->snapshots[1].valid = 1u;
    strcpy(cfg->snapshots[1].name, "HEADCPY 25");
    cfg->snapshots[1].keyer               = cfg->keyer;
    cfg->snapshots[1].pitch_hz            = 650u;
    cfg->snapshots[1].tone_shift          = 1u;
    cfg->snapshots[1].train               = cfg->train;
    cfg->snapshots[1].train.listen_wpm    = 25u;
    cfg->snapshots[1].train.pace_wpm      = 15u;
    cfg->snapshots[1].train.source        = TSRC_WORDS;
    cfg->snapshots[1].train.gen_display   = GDISP_WORD;
    cfg->snapshots[1].train.word_doubler  = WDBL_LESS_ICS;

    init_default_channels(cfg->channels);
}

void CW_StoreDefaultProgress(cw_progress_t *prog)
{
    memset(prog, 0, sizeof(*prog));
    prog->lesson[CW_COURSE_M32]    = 2u;
    prog->lesson[CW_COURSE_LCWO]   = 2u;
    prog->lesson[CW_COURSE_CWA]    = 4u;
    prog->lesson[CW_COURSE_LICW]   = 3u;
    prog->lesson[CW_COURSE_CUSTOM] = 2u;

    /* Default custom course = common QSO chars */
    const char *def_cust = "KMURESNAPTLWIJZFOYVGQHBCDX1234567890";
    prog->custom_len = (uint8_t)strlen(def_cust);
    for (uint8_t i = 0u; i < prog->custom_len; i++)
        prog->custom_course[i] = (uint8_t)def_cust[i];

    /* Default Practice Set = notoriously tricky characters */
    const char *def_prac = "H5BV4FQLYCPX";
    prog->practice_len = (uint8_t)strlen(def_prac);
    for (uint8_t i = 0u; i < prog->practice_len; i++)
        prog->practice_set[i] = (uint8_t)def_prac[i];
}

static bool read_ab_record(uint32_t addr_a, uint32_t addr_b, uint32_t magic,
                           void *dst, uint16_t size,
                           uint32_t *out_seq, uint8_t *out_copy)
{
    store_hdr_t ha, hb;
    bool va = false, vb = false;

    /* Support seamless forward migration when struct grows (ha.length <= size) */
    PY25Q16_ReadBuffer(addr_a, &ha, sizeof(ha));
    if (ha.magic == magic && ha.version == STORE_VERSION && ha.length > 0u && ha.length <= size) {
        memset(dst, 0, size);
        PY25Q16_ReadBuffer(addr_a + sizeof(store_hdr_t), dst, ha.length);
        if (CW_Crc32(dst, ha.length) == ha.crc32)
            va = true;
    }

    PY25Q16_ReadBuffer(addr_b, &hb, sizeof(hb));
    if (hb.magic == magic && hb.version == STORE_VERSION && hb.length > 0u && hb.length <= size) {
        /* If A is valid and newer, don't overwrite dst unless B is newer */
        if (!va || hb.seq > ha.seq) {
            uint8_t verify_ok = 0u;
            memset(dst, 0, size);
            PY25Q16_ReadBuffer(addr_b + sizeof(store_hdr_t), dst, hb.length);
            if (CW_Crc32(dst, hb.length) == hb.crc32)
                verify_ok = 1u;
            if (verify_ok) {
                vb = true;
            } else if (va) {
                memset(dst, 0, size);
                PY25Q16_ReadBuffer(addr_a + sizeof(store_hdr_t), dst, ha.length);
            }
        }
    }

    if (vb) {
        *out_seq  = hb.seq;
        *out_copy = 1u;
        return true;
    }
    if (va) {
        *out_seq  = ha.seq;
        *out_copy = 0u;
        return true;
    }
    return false;
}

static bool write_ab_record(uint32_t addr_a, uint32_t addr_b, uint32_t magic,
                            const void *src, uint16_t size,
                            uint32_t *io_seq, uint8_t *io_copy)
{
    const uint8_t  next_copy = (*io_copy == 0u) ? 1u : 0u;
    const uint32_t target    = (next_copy == 0u) ? addr_a : addr_b;
    const uint32_t next_seq  = *io_seq + 1u;

    store_hdr_t hdr = {
        .magic   = magic,
        .version = STORE_VERSION,
        .length  = size,
        .seq     = next_seq,
        .crc32   = CW_Crc32(src, size),
    };

    PY25Q16_SectorErase(target);
    PY25Q16_WriteBuffer(target, &hdr, sizeof(hdr), true);
    PY25Q16_WriteBuffer(target + sizeof(hdr), src, size, true);

    /* Read-back header check */
    store_hdr_t chk;
    PY25Q16_ReadBuffer(target, &chk, sizeof(chk));
    if (chk.magic != hdr.magic || chk.seq != hdr.seq || chk.crc32 != hdr.crc32)
        return false;

    *io_seq  = next_seq;
    *io_copy = next_copy;
    return true;
}

static void clamp_settings(cw_settings_t *c)
{
    if (!IS_FREQ_VALID(c->freq_10hz)) c->freq_10hz = 14405000u;
    if (c->step_idx >= CW_STEP_COUNT) c->step_idx = 2u;
    if (c->power >= 7u)               c->power = 0u;
    if (c->squelch > 9u)              c->squelch = 0u;
    if (c->agc_mode >= 4u)            c->agc_mode = 0u;
    if (c->break_in_idx >= 9u)        c->break_in_idx = 3u;
    if (c->tot_s < 15u || c->tot_s > 240u) c->tot_s = 60u;
    if (c->keyer.mode >= CWK_MODE_COUNT)   c->keyer.mode = CWK_IAMBIC_B;
    if (c->keyer.wpm < 5u || c->keyer.wpm > 60u) c->keyer.wpm = 18u;
    if (c->keyer.weight_pct < 35u || c->keyer.weight_pct > 65u) c->keyer.weight_pct = 50u;
    if (c->pitch_hz < 350u || c->pitch_hz > 1000u) c->pitch_hz = 700u;
    if (c->sidetone_vol > 15u)        c->sidetone_vol = 10u;
    if (c->train.course >= CW_COURSE_COUNT) c->train.course = CW_COURSE_M32;
    if (c->train.listen_wpm < 5u || c->train.listen_wpm > 60u) c->train.listen_wpm = 20u;
    if (c->train.pace_wpm < 5u || c->train.pace_wpm > 60u)     c->train.pace_wpm = 10u;
    if (c->train.key_wpm < 5u || c->train.key_wpm > 60u)       c->train.key_wpm = 18u;
    if (c->train.ics_dits < 3u || c->train.ics_dits > 45u)     c->train.ics_dits = 3u;
    if (c->train.iws_dits < 6u || c->train.iws_dits > 105u)    c->train.iws_dits = 7u;
    if (c->contrast > 20u)            c->contrast = 10u;
    if (c->backlight_max > 10u)       c->backlight_max = 8u;
    if (c->backlight_min > 10u)       c->backlight_min = 1u;
    c->my_call[sizeof(c->my_call) - 1u] = '\0';
}

static void clamp_progress(cw_progress_t *p)
{
    if (p->win_n > 50u)    p->win_n = 50u;
    if (p->newest_n > 20u) p->newest_n = 20u;
    for (uint8_t i = 0u; i < CW_COURSE_COUNT; i++) {
        if (p->lesson[i] < 2u || p->lesson[i] > MORSE_SYMBOLS)
            p->lesson[i] = (i == CW_COURSE_CWA) ? 4u : ((i == CW_COURSE_LICW) ? 3u : 2u);
    }
    for (uint8_t i = 0u; i < MORSE_SYMBOLS; i++) {
        if (p->right[i] > p->tries[i])
            p->right[i] = p->tries[i];
    }
    if (p->practice_len > CW_PRACTICE_MAX) p->practice_len = CW_PRACTICE_MAX;
    if (p->custom_len > MORSE_SYMBOLS)     p->custom_len = MORSE_SYMBOLS;
}

static void default_learn(void)
{
    memset(&gCwLearn, 0, sizeof(gCwLearn));
    gCwLearn.win_course   = (gCwCfg.train.course < CW_COURSE_COUNT) ? gCwCfg.train.course : 0u;
    gCwLearn.prog_prompts = gCwProg.total_prompts;
}

static void default_learn_cfg(void)
{
    memset(&gCwLearnCfg, 0, sizeof(gCwLearnCfg));
    gCwLearnCfg.listen_check = 1u;
    gCwLearnCfg.auto_pace    = 1u;
}

static void load_learn(void)
{
    if (!read_ab_record(STORE_LCFG_ADDR_A, STORE_LCFG_ADDR_B, STORE_MAGIC_LCFG,
                        &gCwLearnCfg, sizeof(gCwLearnCfg), &s_lcfg_seq, &s_lcfg_copy))
    {
        default_learn_cfg();
        s_lcfg_seq  = 0u;
        s_lcfg_copy = 1u;
    }

    if (!read_ab_record(STORE_LEARN_ADDR_A, STORE_LEARN_ADDR_B, STORE_MAGIC_LEARN,
                        &gCwLearn, sizeof(gCwLearn), &s_learn_seq, &s_learn_copy))
    {
        s_learn_seq  = 0u;
        s_learn_copy = 1u;
        default_learn();
    } else if (gCwProg.total_prompts + 64u < gCwLearn.prog_prompts) {
        /* v1.0.0 was used to wipe the progress: old recognition data must not survive.
         * (A lost last save only costs a few prompts, never this many.) */
        default_learn();
    }

    if (gCwLearn.win_course >= CW_COURSE_COUNT) gCwLearn.win_course = 0u;
    if (gCwLearn.pace_n > 16u) gCwLearn.pace_n = 0u;
    for (uint8_t i = 0u; i < MORSE_SYMBOLS; i++) {
        if (gCwLearn.recent_n[i] > 8u) gCwLearn.recent_n[i] = 8u;
        if (gCwLearn.box[i] > 5u)      gCwLearn.box[i] = 5u;
    }
    CW_StoreSelectCourse(gCwCfg.train.course);
}

void CW_StoreSelectCourse(uint8_t course)
{
    if (course >= CW_COURSE_COUNT || course == gCwLearn.win_course)
        return;
    cw_window_t *out = &gCwLearn.park[gCwLearn.win_course];
    out->win        = gCwProg.win;
    out->win_n      = gCwProg.win_n;
    out->newest_win = gCwProg.newest_win;
    out->newest_n   = gCwProg.newest_n;

    cw_window_t *in = &gCwLearn.park[course];
    gCwProg.win        = in->win;
    gCwProg.win_n      = (in->win_n <= 50u) ? in->win_n : 50u;
    gCwProg.newest_win = in->newest_win;
    gCwProg.newest_n   = (in->newest_n <= 20u) ? in->newest_n : 20u;
    gCwLearn.win_course = course;
}

void CW_StoreSyncDriverShim(void)
{
    gEeprom.BACKLIGHT_TIME = gCwCfg.backlight_time;
    gEeprom.BACKLIGHT_MAX  = gCwCfg.backlight_max;
    gEeprom.BACKLIGHT_MIN  = gCwCfg.backlight_min;
    gEeprom.BATTERY_TYPE   = gCwCfg.battery_type;
    gSetting_set_ctr       = gCwCfg.contrast;
    gSetting_set_inv       = gCwCfg.invert;
}

void CW_StoreInit(void)
{
    if (!read_ab_record(STORE_CFG_ADDR_A, STORE_CFG_ADDR_B, STORE_MAGIC_CFG,
                        &gCwCfg, sizeof(gCwCfg), &s_cfg_seq, &s_cfg_copy))
    {
        CW_StoreDefaultSettings(&gCwCfg);
        s_cfg_seq  = 0u;
        s_cfg_copy = 1u;
        (void)CW_StoreSaveSettings();
    } else {
        clamp_settings(&gCwCfg);
    }

    if (!read_ab_record(STORE_PROG_ADDR_A, STORE_PROG_ADDR_B, STORE_MAGIC_PROG,
                        &gCwProg, sizeof(gCwProg), &s_prog_seq, &s_prog_copy))
    {
        CW_StoreDefaultProgress(&gCwProg);
        s_prog_seq  = 0u;
        s_prog_copy = 1u;
        (void)CW_StoreSaveProgress();
    } else {
        clamp_progress(&gCwProg);
    }

    load_learn();

    /* Seed default File Player text if Sector 4 is empty */
    store_hdr_t fh;
    PY25Q16_ReadBuffer(STORE_FILE_ADDR, &fh, sizeof(fh));
    if (fh.magic != STORE_MAGIC_FILE || fh.version != STORE_VERSION ||
        fh.length == 0u || fh.length > CW_FILE_MAX_BYTES)
    {
        char def_txt[384];
        const uint16_t len = CW_CorporaGetDefaultFileText(def_txt, sizeof(def_txt));
        (void)CW_StoreWriteFileText(def_txt, len);
    }

    CW_StoreSyncDriverShim();
}

bool CW_StoreSaveSettings(void)
{
    CW_StoreSyncDriverShim();
    return write_ab_record(STORE_CFG_ADDR_A, STORE_CFG_ADDR_B, STORE_MAGIC_CFG,
                           &gCwCfg, sizeof(gCwCfg), &s_cfg_seq, &s_cfg_copy);
}

bool CW_StoreSaveProgress(void)
{
    if (!gCwCfg.train.save_progress)
        return true; /* Guest mode: intentionally keep flash untouched */
    return write_ab_record(STORE_PROG_ADDR_A, STORE_PROG_ADDR_B, STORE_MAGIC_PROG,
                           &gCwProg, sizeof(gCwProg), &s_prog_seq, &s_prog_copy);
}

bool CW_StoreSaveLearn(void)
{
    if (!gCwCfg.train.save_progress)
        return true; /* Guest mode */
    gCwLearn.prog_prompts = gCwProg.total_prompts;
    return write_ab_record(STORE_LEARN_ADDR_A, STORE_LEARN_ADDR_B, STORE_MAGIC_LEARN,
                           &gCwLearn, sizeof(gCwLearn), &s_learn_seq, &s_learn_copy);
}

bool CW_StoreSaveLearnCfg(void)
{
    return write_ab_record(STORE_LCFG_ADDR_A, STORE_LCFG_ADDR_B, STORE_MAGIC_LCFG,
                           &gCwLearnCfg, sizeof(gCwLearnCfg), &s_lcfg_seq, &s_lcfg_copy);
}

void CW_StoreResetProgress(void)
{
    CW_StoreDefaultProgress(&gCwProg);
    default_learn();
    (void)write_ab_record(STORE_LEARN_ADDR_A, STORE_LEARN_ADDR_B, STORE_MAGIC_LEARN,
                          &gCwLearn, sizeof(gCwLearn), &s_learn_seq, &s_learn_copy);
    /* Always commit explicit reset even if guest mode is toggled on */
    (void)write_ab_record(STORE_PROG_ADDR_A, STORE_PROG_ADDR_B, STORE_MAGIC_PROG,
                          &gCwProg, sizeof(gCwProg), &s_prog_seq, &s_prog_copy);
}

void CW_StoreFactoryReset(void)
{
    CW_StoreDefaultSettings(&gCwCfg);
    (void)CW_StoreSaveSettings();
    default_learn_cfg();
    (void)CW_StoreSaveLearnCfg();
    CW_StoreResetProgress();
}

bool CW_StoreSaveSnapshot(uint8_t slot, const char *name)
{
    if (slot >= CW_SNAP_COUNT) return false;
    cw_snapshot_t *sn = &gCwCfg.snapshots[slot];
    sn->valid      = 1u;
    sn->keyer      = gCwCfg.keyer;
    sn->pitch_hz   = gCwCfg.pitch_hz;
    sn->tone_shift = gCwCfg.tone_shift;
    sn->train      = gCwCfg.train;
    if (name && name[0]) {
        strncpy(sn->name, name, sizeof(sn->name) - 1u);
        sn->name[sizeof(sn->name) - 1u] = '\0';
    } else if (!sn->name[0]) {
        sn->name[0] = 'S';
        sn->name[1] = 'N';
        sn->name[2] = 'A';
        sn->name[3] = 'P';
        sn->name[4] = ' ';
        sn->name[5] = (char)('1' + slot);
        sn->name[6] = '\0';
    }
    return CW_StoreSaveSettings();
}

bool CW_StoreRecallSnapshot(uint8_t slot)
{
    if (slot >= CW_SNAP_COUNT || !gCwCfg.snapshots[slot].valid)
        return false;
    const cw_snapshot_t *sn = &gCwCfg.snapshots[slot];
    /* Like Morserino-32: recall training & keyer style while keeping user's
     * current WPM, volume, lesson progress, and polarity intact. */
    const uint8_t cur_wpm  = gCwCfg.keyer.wpm;
    const bool    cur_swap = gCwCfg.keyer.swap;
    gCwCfg.keyer      = sn->keyer;
    gCwCfg.keyer.wpm  = cur_wpm;
    gCwCfg.keyer.swap = cur_swap;
    gCwCfg.pitch_hz   = sn->pitch_hz;
    gCwCfg.tone_shift = sn->tone_shift;
    gCwCfg.train      = sn->train;
    if (gCwCfg.train.course != gCwLearn.win_course) {
        CW_StoreSelectCourse(gCwCfg.train.course);
        (void)CW_StoreSaveProgress();
        (void)CW_StoreSaveLearn();
    }
    return CW_StoreSaveSettings();
}

bool CW_StoreDeleteSnapshot(uint8_t slot)
{
    if (slot >= CW_SNAP_COUNT) return false;
    memset(&gCwCfg.snapshots[slot], 0, sizeof(gCwCfg.snapshots[slot]));
    return CW_StoreSaveSettings();
}

uint16_t CW_StoreReadFileText(char *dst, uint16_t cap)
{
    if (!dst || cap < 2u) return 0u;
    store_hdr_t fh;
    PY25Q16_ReadBuffer(STORE_FILE_ADDR, &fh, sizeof(fh));
    if (fh.magic != STORE_MAGIC_FILE || fh.version != STORE_VERSION ||
        fh.length == 0u || fh.length > CW_FILE_MAX_BYTES)
    {
        return CW_CorporaGetDefaultFileText(dst, cap);
    }
    uint16_t n = fh.length;
    if (n >= cap) n = (uint16_t)(cap - 1u);
    PY25Q16_ReadBuffer(STORE_FILE_ADDR + sizeof(fh), dst, n);
    dst[n] = '\0';
    return n;
}

bool CW_StoreWriteFileText(const char *src, uint16_t len)
{
    if (!src || len == 0u) return false;
    if (len > CW_FILE_MAX_BYTES) len = CW_FILE_MAX_BYTES;
    store_hdr_t fh = {
        .magic   = STORE_MAGIC_FILE,
        .version = STORE_VERSION,
        .length  = len,
        .seq     = 1u,
        .crc32   = CW_Crc32(src, len),
    };
    PY25Q16_SectorErase(STORE_FILE_ADDR);
    PY25Q16_WriteBuffer(STORE_FILE_ADDR, &fh, sizeof(fh), true);
    PY25Q16_WriteBuffer(STORE_FILE_ADDR + sizeof(fh), src, len, true);
    gCwProg.file_word_ptr = 0u;
    return true;
}
