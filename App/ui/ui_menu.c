#include "ui/ui_menu.h"
#include "ui/helper.h"

#include <string.h>

#include "cw/cw_rf.h"
#include "cw/cw_storage.h"
#include "cw/morse_tables.h"
#include "driver/backlight.h"
#include "driver/st7565.h"
#include "external/printf/printf.h"
#include "misc.h"
#include "trainer/cw_corpora.h"
#include "trainer/morse_trainer.h"
#include "ui/multiboot.h"
#include "ui/ui_trx.h"
#include "version.h"

menu_state_t gMenuState;

/* ---- Option name tables ------------------------------------------------- */
static const char *const kCourseNames[5]  = { "M32", "LCWO", "CWA", "LICW", "CUST" };
static const char *const kSrcNames[8]     = { "RAND", "ABBR", "WORDS", "CALLS", "PRFX", "MIXED", "FILE", "PRAC" };
static const char *const kRandOptNames[10]= { "ALL", "ALPHA", "NUM", "PUNCT", "PROS", "ALNUM", "N+PNC", "P+PRO", "A+N+P", "N+P+P" };
static const char *const kRegionNames[8]  = { "ALL", "EU", "NA", "SA", "AF", "AS", "OC", "VK/ZL" };
static const char *const kKeyerNames[5]   = { "STRGT", "IAMBA", "IAMBB", "ULTIM", "NONSQ" };
static const char *const kKeyInNames[4]   = { "PTT", "3.5MM", "SIDE", "BOTH" };
static const char *const kShiftNames[3]   = { "OFF", "+1/2", "-1/2" };
static const char *const kSerNames[4]     = { "OFF", "KEYER", "DEC", "ALL" };
static const char *const kPwrNames[7]     = { "LOW1", "LOW2", "LOW3", "LOW4", "LOW5", "MID", "HIGH" };
static const char *const kAgcNames[4]     = { "AUTO", "FAST", "SLOW", "MAN" };
static const char *const kStepNames[CW_STEP_COUNT] = {
    "10Hz", "20Hz", "50Hz", "100Hz", "250Hz", "500Hz", "1kHz", "2.5k", "5kHz", "12.5k"
};
static const char *const kPromptNames[3]  = { "SOUND", "TEXT", "BOTH" };
static const char *const kGenDispNames[3] = { "OFF", "CHAR", "WORD" };
static const char *const kWdblNames[4]    = { "OFF", "2x", "2xICS", "2xWPM" };
static const char *const kBoostNames[3]   = { "OFF", "3xMOD", "8xSTR" };
static const char *const kQsoStyle[3]     = { "STD", "SOTA", "TEST" };
static const char *const kQsoDiff[3]      = { "EASY", "NORM", "FAST" };

/* Character alphabet for on-radio text editor */
static const char kEditCharset[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 /<>=?+-";

static uint8_t view_item_count(menu_view_t v)
{
    switch (v) {
        case MVIEW_CATS:         return 6u;
        case MVIEW_TRAINER_HUB:  return 12u;
        case MVIEW_TRAINER_OPTS: return 35u;
        case MVIEW_KEYER_AUDIO:  return 17u;
        case MVIEW_RADIO_SYS:    return 22u;
        case MVIEW_SNAPSHOTS:    return CW_SNAP_COUNT;
        default:                 return 0u;
    }
}

void UI_MenuOpen(void)
{
    memset(&gMenuState, 0, sizeof(gMenuState));
    gMenuState.view = MVIEW_CATS;
}

void UI_MenuOpenView(menu_view_t view)
{
    gMenuState.editing      = false;
    gMenuState.confirm_cnt  = 0u;
    gMenuState.view         = view;
    gMenuState.cursor       = 0u;
    gMenuState.flash_ticks  = 0u;
}

static void flash_msg(const char *msg)
{
    strncpy(gMenuState.status_flash, msg, sizeof(gMenuState.status_flash) - 1u);
    gMenuState.status_flash[sizeof(gMenuState.status_flash) - 1u] = '\0';
    gMenuState.flash_ticks = 12u;
}

/* ---- Read/Write parameter abstraction for Opts, Keyer, Radio views ------ */
typedef struct {
    const char *label;
    int32_t     val;
    int32_t     min_v;
    int32_t     max_v;
    int32_t     step;
    bool        is_action;
} param_desc_t;

static void describe_item(menu_view_t view, uint8_t idx, param_desc_t *d, char *val_str)
{
    memset(d, 0, sizeof(*d));
    val_str[0] = '\0';
    const mtrain_prefs_t *tp = &gCwCfg.train;
    const uint8_t c = (tp->course < CW_COURSE_COUNT) ? tp->course : 0u;

    if (view == MVIEW_CATS) {
        static const char *const kCats[6] = {
            "1 Transceiver",
            "2 Guided Course",
            "3 Morse Trainer",
            "4 Progress/Stat",
            "5 Keyer & Audio",
            "6 Radio & Sys"
        };
        d->label     = kCats[idx];
        d->is_action = true;
        if (idx == 0u)      strcpy(val_str, "TRX");
        else if (idx == 1u) {
            if ((gCwProg.once & CW_ONCE_EXPLORE) == 0u) strcpy(val_str, "GO!");
            else sprintf(val_str, "L%02u", (unsigned)gCwProg.lesson[c]);
        }
        else if (idx == 2u) strcpy(val_str, ">");
        else if (idx == 3u) sprintf(val_str, "%u%%", (unsigned)MT_GetWindowPct());
        else                strcpy(val_str, ">");
        return;
    }

    if (view == MVIEW_TRAINER_HUB) {
        static const char *const kHub[12] = {
            "Today Session",
            "Koch Learn Char",
            "Koch Preview",
            "Koch Generator",
            "Koch Echo Train",
            "Echo Trainer",
            "CW Generator",
            "QSO Bot",
            "Free Keyer",
            "Paddle Check",
            "Trainer Options",
            "Snapshots"
        };
        d->label     = kHub[idx];
        d->is_action = true;
        if (idx <= 4u)      sprintf(val_str, "L%02u", (unsigned)gCwProg.lesson[c]);
        else if (idx <= 6u) strcpy(val_str, kSrcNames[tp->source % TSRC_COUNT]);
        else if (idx == 7u) strcpy(val_str, kQsoStyle[tp->qso_style % 3u]);
        else if (idx == 8u) sprintf(val_str, "%uW", (unsigned)gCwCfg.keyer.wpm);
        else if (idx == 9u) strcpy(val_str, "TST");
        else                strcpy(val_str, ">");
        return;
    }

    if (view == MVIEW_TRAINER_OPTS) {
        uint8_t syms[MORSE_SYMBOLS], lmin = 2u, lmax = MORSE_SYMBOLS;
        uint64_t smask = 0ULL;
        if (idx == 2u) {
            CW_CorporaLoadCourse(c, tp->licw_carousel, gCwProg.custom_course, gCwProg.custom_len,
                                 syms, &lmin, &lmax, &smask);
        }
        switch (idx) {
            case 0:  d->label = "Course";      d->val = tp->course;         d->min_v = 0; d->max_v = 4;  d->step = 1; strcpy(val_str, kCourseNames[tp->course % 5u]); break;
            case 1:  d->label = "LICW Entry";  d->val = tp->licw_carousel;  d->min_v = 0; d->max_v = 13; d->step = 1; sprintf(val_str, "%s%u", tp->licw_carousel < 6u ? "B1:" : "B2:", (unsigned)(tp->licw_carousel + 1u)); break;
            case 2:  d->label = "Koch Lesson"; d->val = gCwProg.lesson[c];  d->min_v = lmin; d->max_v = lmax; d->step = 1; {
                        char lb[6];
                        uint8_t l = gCwProg.lesson[c];
                        if (l < 1u) l = 1u;
                        if (l > lmax) l = lmax;
                        MORSE_Label(syms[l - 1u], lb, sizeof(lb));
                        sprintf(val_str, "%u:%s", (unsigned)l, lb);
                     } break;
            case 3:  d->label = "Source";      d->val = tp->source;         d->min_v = 0; d->max_v = 7;  d->step = 1; strcpy(val_str, kSrcNames[tp->source % 8u]); break;
            case 4:  d->label = "Rand Subset"; d->val = tp->rand_subset;    d->min_v = 0; d->max_v = 9;  d->step = 1; strcpy(val_str, kRandOptNames[tp->rand_subset % 10u]); break;
            case 5:  d->label = "Group Len";   d->val = tp->rand_len;       d->min_v = 1; d->max_v = 10; d->step = 1;
                     if (tp->rand_len <= 6u) sprintf(val_str, "%u", (unsigned)tp->rand_len);
                     else                    sprintf(val_str, "2-%u", (unsigned)(tp->rand_len - 4u));
                     break;
            case 6:  d->label = "Listen WPM";  d->val = tp->listen_wpm;     d->min_v = 5; d->max_v = 60; d->step = 1; sprintf(val_str, "%u", (unsigned)tp->listen_wpm); break;
            case 7:  d->label = "Pace (Eff)";  d->val = tp->pace_wpm;       d->min_v = 5; d->max_v = tp->listen_wpm; d->step = 1; sprintf(val_str, "%u", (unsigned)tp->pace_wpm); break;
            case 8:  d->label = "Key WPM";     d->val = tp->key_wpm;        d->min_v = 5; d->max_v = 60; d->step = 1; sprintf(val_str, "%u", (unsigned)tp->key_wpm); break;
            case 9:  d->label = "Spacing Mode";d->val = tp->manual_spacing; d->min_v = 0; d->max_v = 1;  d->step = 1; strcpy(val_str, tp->manual_spacing ? "DITS" : "FARN"); break;
            case 10: d->label = "Inter-Char";  d->val = tp->ics_dits;       d->min_v = 3; d->max_v = 45; d->step = 1; sprintf(val_str, "%ud", (unsigned)tp->ics_dits); break;
            case 11: d->label = "Inter-Word";  d->val = tp->iws_dits;       d->min_v = 6; d->max_v = 105;d->step = 1; sprintf(val_str, "%ud", (unsigned)tp->iws_dits); break;
            case 12: d->label = "Echo Prompt"; d->val = tp->echo_prompt;    d->min_v = 0; d->max_v = 2;  d->step = 1; strcpy(val_str, kPromptNames[tp->echo_prompt % 3u]); break;
            case 13: d->label = "Echo Retries";d->val = tp->echo_retries;   d->min_v = 0; d->max_v = 7;  d->step = 1; if (tp->echo_retries == 7u) strcpy(val_str, "INF"); else sprintf(val_str, "%u", (unsigned)tp->echo_retries); break;
            case 14: d->label = "Think Time";  d->val = tp->echo_think_s;   d->min_v = 2; d->max_v = 30; d->step = 1; sprintf(val_str, "%us", (unsigned)tp->echo_think_s); break;
            case 15: d->label = "Answer Wait"; d->val = tp->echo_wait_ds;   d->min_v = 10; d->max_v = 100; d->step = 5; sprintf(val_str, "%u.%us", (unsigned)(tp->echo_wait_ds / 10u), (unsigned)(tp->echo_wait_ds % 10u)); break;
            case 16: d->label = "Echo MaxWPM"; d->val = tp->echo_max_wpm;   d->min_v = 0; d->max_v = 50; d->step = 5; if (tp->echo_max_wpm == 0u) strcpy(val_str, "OFF"); else sprintf(val_str, "%u", (unsigned)tp->echo_max_wpm); break;
            case 17: d->label = "Confirm Tone";d->val = tp->confirm_tone;   d->min_v = 0; d->max_v = 1;  d->step = 1; strcpy(val_str, tp->confirm_tone ? "ON" : "OFF"); break;
            case 18: d->label = "Adapt Speed"; d->val = tp->adapt_speed;    d->min_v = 0; d->max_v = 1;  d->step = 1; strcpy(val_str, tp->adapt_speed ? "ON" : "OFF"); break;
            case 19: d->label = "Weak Boost";  d->val = tp->weak_boost;     d->min_v = 0; d->max_v = 2;  d->step = 1; strcpy(val_str, kBoostNames[tp->weak_boost % 3u]); break;
            case 20: d->label = "Gen Display"; d->val = tp->gen_display;    d->min_v = 0; d->max_v = 2;  d->step = 1; strcpy(val_str, kGenDispNames[tp->gen_display % 3u]); break;
            case 21: d->label = "Each Word 2x";d->val = tp->word_doubler;   d->min_v = 0; d->max_v = 3;  d->step = 1; strcpy(val_str, kWdblNames[tp->word_doubler % 4u]); break;
            case 22: d->label = "Auto-Stop";   d->val = tp->auto_stop;      d->min_v = 0; d->max_v = 1;  d->step = 1; strcpy(val_str, tp->auto_stop ? "ON" : "OFF"); break;
            case 23: d->label = "Max Words";   d->val = tp->max_words;      d->min_v = 0; d->max_v = 250;d->step = 5; if (tp->max_words == 0u) strcpy(val_str, "UNL"); else sprintf(val_str, "%u", (unsigned)tp->max_words); break;
            case 24: d->label = "Word Length"; d->val = tp->max_word_len;   d->min_v = 0; d->max_v = 6;  d->step = 1; if (tp->max_word_len == 0u) strcpy(val_str, "UNL"); else if (tp->max_word_len == 6u) strcpy(val_str, "4+"); else sprintf(val_str, "<=%u", (unsigned)(tp->max_word_len + 1u)); break;
            case 25: d->label = "Abbr Length"; d->val = tp->max_abbr_len;   d->min_v = 0; d->max_v = 5;  d->step = 1; if (tp->max_abbr_len == 0u) strcpy(val_str, "UNL"); else sprintf(val_str, "<=%u", (unsigned)(tp->max_abbr_len + 1u)); break;
            case 26: d->label = "Call Region"; d->val = tp->call_region;    d->min_v = 0; d->max_v = 7;  d->step = 1; strcpy(val_str, kRegionNames[tp->call_region % 8u]); break;
            case 27: d->label = "Session Min"; d->val = tp->session_min;    d->min_v = 0; d->max_v = 30; d->step = 1; if (tp->session_min == 0u) strcpy(val_str, "UNL"); else sprintf(val_str, "%um", (unsigned)tp->session_min); break;
            case 28: d->label = "File Order";  d->val = tp->randomize_file; d->min_v = 0; d->max_v = 1;  d->step = 1; strcpy(val_str, tp->randomize_file ? "RND" : "SEQ"); break;
            case 29: d->label = "QSO Style";   d->val = tp->qso_style;      d->min_v = 0; d->max_v = 2;  d->step = 1; strcpy(val_str, kQsoStyle[tp->qso_style % 3u]); break;
            case 30: d->label = "QSO Diff";    d->val = tp->qso_diff;       d->min_v = 0; d->max_v = 2;  d->step = 1; strcpy(val_str, kQsoDiff[tp->qso_diff % 3u]); break;
            case 31: d->label = "Save Progr."; d->val = tp->save_progress;  d->min_v = 0; d->max_v = 1;  d->step = 1; strcpy(val_str, tp->save_progress ? "ON" : "GUEST"); break;
            case 32: d->label = "Listen Check";d->val = gCwLearnCfg.listen_check; d->min_v = 0; d->max_v = 1; d->step = 1; strcpy(val_str, gCwLearnCfg.listen_check ? "ON" : "OFF"); break;
            case 33: d->label = "Auto Pace";   d->val = gCwLearnCfg.auto_pace;    d->min_v = 0; d->max_v = 1; d->step = 1; strcpy(val_str, gCwLearnCfg.auto_pace ? "ON" : "OFF"); break;
            case 34: d->label = "QSO Text";    d->val = gCwLearnCfg.qso_text;     d->min_v = 0; d->max_v = 1; d->step = 1; strcpy(val_str, gCwLearnCfg.qso_text ? "SHOW" : "HIDE"); break;
            default: d->label = ""; break;
        }
        return;
    }

    if (view == MVIEW_KEYER_AUDIO) {
        switch (idx) {
            case 0:  d->label = "Keyer Mode";  d->val = gCwCfg.keyer.mode;           d->min_v = 0;  d->max_v = 4;    d->step = 1;  strcpy(val_str, kKeyerNames[gCwCfg.keyer.mode % 5u]); break;
            case 1:  d->label = "Keyer WPM";   d->val = gCwCfg.keyer.wpm;            d->min_v = 5;  d->max_v = 60;   d->step = 1;  sprintf(val_str, "%u", (unsigned)gCwCfg.keyer.wpm); break;
            case 2:  d->label = "Curtis Dit%"; d->val = gCwCfg.keyer.curtis_dit_pct; d->min_v = 0;  d->max_v = 100;  d->step = 5;  sprintf(val_str, "%u%%", (unsigned)gCwCfg.keyer.curtis_dit_pct); break;
            case 3:  d->label = "Curtis Dah%"; d->val = gCwCfg.keyer.curtis_dah_pct; d->min_v = 0;  d->max_v = 100;  d->step = 5;  sprintf(val_str, "%u%%", (unsigned)gCwCfg.keyer.curtis_dah_pct); break;
            case 4:  d->label = "Preset EnhB"; d->is_action = true; strcpy(val_str, "40/40"); break;
            case 5:  d->label = "Preset ClsB"; d->is_action = true; strcpy(val_str, "0/0"); break;
            case 6:  d->label = "Weight %";    d->val = gCwCfg.keyer.weight_pct;     d->min_v = 35; d->max_v = 65;   d->step = 1;  sprintf(val_str, "%u%%", (unsigned)gCwCfg.keyer.weight_pct); break;
            case 7:  d->label = "Auto Space";  d->val = gCwCfg.keyer.acs_dits;       d->min_v = 0;  d->max_v = 4;    d->step = 1;  if (gCwCfg.keyer.acs_dits < 2u) strcpy(val_str, "OFF"); else sprintf(val_str, "%ud", (unsigned)gCwCfg.keyer.acs_dits); break;
            case 8:  d->label = "Latency";     d->val = gCwCfg.keyer.latency_eighths;d->min_v = 0;  d->max_v = 8;    d->step = 1;  sprintf(val_str, "%u/8", (unsigned)gCwCfg.keyer.latency_eighths); break;
            case 9:  d->label = "Paddle Swap"; d->val = gCwCfg.keyer.swap ? 1 : 0;   d->min_v = 0;  d->max_v = 1;    d->step = 1;  strcpy(val_str, gCwCfg.keyer.swap ? "REV" : "NORM"); break;
            case 10: d->label = "Key Input";   d->val = gCwCfg.key_input;            d->min_v = 0;  d->max_v = 3;    d->step = 1;  strcpy(val_str, kKeyInNames[gCwCfg.key_input % 4u]); break;
            case 11: d->label = "CW Pitch Hz"; d->val = gCwCfg.pitch_hz;             d->min_v = 350;d->max_v = 1000; d->step = 25; sprintf(val_str, "%u", (unsigned)gCwCfg.pitch_hz); break;
            case 12: d->label = "Sidetone";    d->val = gCwCfg.sidetone_vol;         d->min_v = 0;  d->max_v = 15;   d->step = 1;  sprintf(val_str, "%u/15", (unsigned)gCwCfg.sidetone_vol); break;
            case 13: d->label = "Tone Shift";  d->val = gCwCfg.tone_shift;           d->min_v = 0;  d->max_v = 2;    d->step = 1;  strcpy(val_str, kShiftNames[gCwCfg.tone_shift % 3u]); break;
            case 14: d->label = "Mem Repeat";  d->val = gCwCfg.mem_repeat_s;         d->min_v = 0;  d->max_v = 60;   d->step = 5;  if (gCwCfg.mem_repeat_s == 0u) strcpy(val_str, "OFF"); else sprintf(val_str, "%us", (unsigned)gCwCfg.mem_repeat_s); break;
            case 15: d->label = "Serial Out";  d->val = gCwCfg.serial_out;           d->min_v = 0;  d->max_v = 3;    d->step = 1;  strcpy(val_str, kSerNames[gCwCfg.serial_out % 4u]); break;
            case 16: d->label = "Spot Tone";   d->is_action = true; strcpy(val_str, "PLAY"); break;
            default: d->label = ""; break;
        }
        return;
    }

    if (view == MVIEW_RADIO_SYS) {
        switch (idx) {
            case 0:  d->label = "CW Pan-Tuner";d->is_action = true; strcpy(val_str, "OPEN"); break;
            case 1:  d->label = "TX Power";    d->val = gCwCfg.power;         d->min_v = 0;    d->max_v = 6;    d->step = 1;  strcpy(val_str, kPwrNames[gCwCfg.power % 7u]); break;
            case 2:  d->label = "Break-In";    d->val = gCwCfg.break_in_idx;  d->min_v = 0;    d->max_v = 8;    d->step = 1;  { uint16_t ms = CW_GetBreakInMs(gCwCfg.break_in_idx); if (ms == 0u) strcpy(val_str, "PRAC"); else sprintf(val_str, "%ums", (unsigned)ms); } break;
            case 3:  d->label = "Squelch";     d->val = gCwCfg.squelch;       d->min_v = 0;    d->max_v = 9;    d->step = 1;  if (gCwCfg.squelch == 0u) strcpy(val_str, "OPEN"); else sprintf(val_str, "%u", (unsigned)gCwCfg.squelch); break;
            case 4:  d->label = "Tune Step";   d->val = gCwCfg.step_idx;      d->min_v = 0;    d->max_v = CW_STEP_COUNT - 1u; d->step = 1; strcpy(val_str, kStepNames[gCwCfg.step_idx % CW_STEP_COUNT]); break;
            case 5:  d->label = "RIT Mode";    d->val = gCwCfg.rit_en;        d->min_v = 0;    d->max_v = 1;    d->step = 1;  strcpy(val_str, gCwCfg.rit_en ? "ON" : "OFF"); break;
            case 6:  d->label = "RIT Offset";  d->val = gCwCfg.rit_10hz * 10; d->min_v = -2000;d->max_v = 2000; d->step = 50; sprintf(val_str, "%+d", (int)(gCwCfg.rit_10hz * 10)); break;
            case 7:  d->label = "RX AGC";      d->val = gCwCfg.agc_mode;      d->min_v = 0;    d->max_v = 3;    d->step = 1;  strcpy(val_str, kAgcNames[gCwCfg.agc_mode % 4u]); break;
            case 8:  d->label = "TX Timeout";  d->val = gCwCfg.tot_s;         d->min_v = 15;   d->max_v = 240;  d->step = 15; sprintf(val_str, "%us", (unsigned)gCwCfg.tot_s); break;
            case 9:  d->label = "XTAL Cal";    d->val = gCwCfg.xtal_cal;      d->min_v = -100; d->max_v = 100;  d->step = 1;  sprintf(val_str, "%+d", (int)gCwCfg.xtal_cal); break;
            case 10: d->label = "My Callsign"; d->is_action = true; strncpy(val_str, gCwCfg.my_call, 9u); val_str[9] = '\0'; break;
            case 11: d->label = "CW Memories"; d->is_action = true; strcpy(val_str, "M1-8"); break;
            case 12: d->label = "CW Channels"; d->is_action = true; strcpy(val_str, "CH32"); break;
            case 13: d->label = "TX Band";     d->val = gCwCfg.tx_unlock;     d->min_v = 0;    d->max_v = 1;    d->step = 1;  strcpy(val_str, gCwCfg.tx_unlock ? "ALL" : "HAM"); break;
            case 14: d->label = "Backlight";   d->val = gCwCfg.backlight_time;d->min_v = 0;    d->max_v = 61;   d->step = 1;  if (gCwCfg.backlight_time == 0u) strcpy(val_str, "OFF"); else if (gCwCfg.backlight_time >= 61u) strcpy(val_str, "ON"); else sprintf(val_str, "%us", (unsigned)(gCwCfg.backlight_time * 5u)); break;
            case 15: d->label = "BL Bright";   d->val = gCwCfg.backlight_max; d->min_v = 1;    d->max_v = 10;   d->step = 1;  sprintf(val_str, "%u", (unsigned)gCwCfg.backlight_max); break;
            case 16: d->label = "Contrast";    d->val = gCwCfg.contrast;      d->min_v = 0;    d->max_v = 20;   d->step = 1;  sprintf(val_str, "%u", (unsigned)gCwCfg.contrast); break;
            case 17: d->label = "Invert LCD";  d->val = gCwCfg.invert;        d->min_v = 0;    d->max_v = 1;    d->step = 1;  strcpy(val_str, gCwCfg.invert ? "ON" : "OFF"); break;
            case 18: d->label = "Flashlight";  d->is_action = true; strcpy(val_str, gTrxState.flashlight_on ? "ON" : "OFF"); break;
            case 19: d->label = "Reset Progr"; d->is_action = true; strcpy(val_str, gMenuState.confirm_cnt ? "SURE?" : "WIPE"); break;
            case 20: d->label = "Factory Rst"; d->is_action = true; strcpy(val_str, gMenuState.confirm_cnt ? "SURE?" : "DFLT"); break;
            case 21: d->label = "About K1-CW"; d->is_action = true; strcpy(val_str, "INFO"); break;
            default: d->label = ""; break;
        }
    }
}

static menu_action_t apply_edit_value(menu_view_t view, uint8_t idx, int32_t v)
{
    mtrain_prefs_t *tp = &gCwCfg.train;
    menu_action_t act = MACT_NONE;

    if (view == MVIEW_TRAINER_OPTS) {
        switch (idx) {
            case 0:  tp->course = (uint8_t)v; CW_StoreSelectCourse(tp->course); break;
            case 1:  tp->licw_carousel = (uint8_t)v; break;
            case 2:  MT_SetLesson((uint8_t)v); break;
            case 3:  tp->source = (uint8_t)v; break;
            case 4:  tp->rand_subset = (uint8_t)v; break;
            case 5:  tp->rand_len = (uint8_t)v; break;
            case 6:  tp->listen_wpm = (uint8_t)v; if (tp->pace_wpm > tp->listen_wpm) tp->pace_wpm = tp->listen_wpm; break;
            case 7:  tp->pace_wpm = (uint8_t)v; break;
            case 8:  tp->key_wpm = (uint8_t)v; break;
            case 9:  tp->manual_spacing = (uint8_t)v; break;
            case 10: tp->ics_dits = (uint8_t)v; if (tp->iws_dits < tp->ics_dits + 4u) tp->iws_dits = (uint8_t)(tp->ics_dits + 4u); break;
            case 11: tp->iws_dits = (uint8_t)v; break;
            case 12: tp->echo_prompt = (uint8_t)v; break;
            case 13: tp->echo_retries = (uint8_t)v; break;
            case 14: tp->echo_think_s = (uint8_t)v; break;
            case 15: tp->echo_wait_ds = (uint8_t)v; break;
            case 16: tp->echo_max_wpm = (uint8_t)v; break;
            case 17: tp->confirm_tone = (uint8_t)v; break;
            case 18: tp->adapt_speed = (uint8_t)v; break;
            case 19: tp->weak_boost = (uint8_t)v; break;
            case 20: tp->gen_display = (uint8_t)v; break;
            case 21: tp->word_doubler = (uint8_t)v; if (v) tp->auto_stop = 0u; break;
            case 22: tp->auto_stop = (uint8_t)v; if (v) tp->word_doubler = 0u; break;
            case 23: tp->max_words = (uint8_t)v; break;
            case 24: tp->max_word_len = (uint8_t)v; break;
            case 25: tp->max_abbr_len = (uint8_t)v; break;
            case 26: tp->call_region = (uint8_t)v; break;
            case 27: tp->session_min = (uint8_t)v; break;
            case 28: tp->randomize_file = (uint8_t)v; break;
            case 29: tp->qso_style = (uint8_t)v; break;
            case 30: tp->qso_diff = (uint8_t)v; break;
            case 31: tp->save_progress = (uint8_t)v; break;
            case 32: gCwLearnCfg.listen_check = (uint8_t)v; break;
            case 33: gCwLearnCfg.auto_pace = (uint8_t)v; break;
            case 34: gCwLearnCfg.qso_text = (uint8_t)v; break;
            default: break;
        }
    } else if (view == MVIEW_KEYER_AUDIO) {
        switch (idx) {
            case 0:  gCwCfg.keyer.mode = (uint8_t)v; break;
            case 1:  gCwCfg.keyer.wpm = (uint8_t)v; gCwCfg.train.key_wpm = (uint8_t)v; break;
            case 2:  gCwCfg.keyer.curtis_dit_pct = (uint8_t)v; break;
            case 3:  gCwCfg.keyer.curtis_dah_pct = (uint8_t)v; break;
            case 6:  gCwCfg.keyer.weight_pct = (uint8_t)v; break;
            case 7:  gCwCfg.keyer.acs_dits = (v == 1) ? 2u : (uint8_t)v; break;
            case 8:  gCwCfg.keyer.latency_eighths = (uint8_t)v; break;
            case 9:  gCwCfg.keyer.swap = (v != 0); break;
            case 10: gCwCfg.key_input = (uint8_t)v; break;
            case 11: gCwCfg.pitch_hz = (uint16_t)v; act = MACT_RF_RECONFIG; break;
            case 12: gCwCfg.sidetone_vol = (uint8_t)v; break;
            case 13: gCwCfg.tone_shift = (uint8_t)v; break;
            case 14: gCwCfg.mem_repeat_s = (uint8_t)v; break;
            case 15: gCwCfg.serial_out = (uint8_t)v; break;
            default: break;
        }
    } else if (view == MVIEW_RADIO_SYS) {
        switch (idx) {
            case 1:  gCwCfg.power = (uint8_t)v; break;
            case 2:  gCwCfg.break_in_idx = (uint8_t)v; break;
            case 3:  gCwCfg.squelch = (uint8_t)v; act = MACT_RF_RECONFIG; break;
            case 4:  gCwCfg.step_idx = (uint8_t)v; break;
            case 5:  gCwCfg.rit_en = (uint8_t)v; act = MACT_RF_RECONFIG; break;
            case 6:  gCwCfg.rit_10hz = (int16_t)(v / 10); act = MACT_RF_RECONFIG; break;
            case 7:  gCwCfg.agc_mode = (uint8_t)v; act = MACT_RF_RECONFIG; break;
            case 8:  gCwCfg.tot_s = (uint8_t)v; break;
            case 9:  gCwCfg.xtal_cal = (int16_t)v; act = MACT_RF_RECONFIG; break;
            case 13: gCwCfg.tx_unlock = (uint8_t)v; break;
            case 14: gCwCfg.backlight_time = (uint8_t)v; act = MACT_LCD_RECONFIG; break;
            case 15: gCwCfg.backlight_max = (uint8_t)v; act = MACT_LCD_RECONFIG; break;
            case 16: gCwCfg.contrast = (uint8_t)v; act = MACT_LCD_RECONFIG; break;
            case 17: gCwCfg.invert = (uint8_t)v; act = MACT_LCD_RECONFIG; break;
            default: break;
        }
    }
    return act;
}

/* ---- Menu Rendering ----------------------------------------------------- */
void UI_MenuRender(void)
{
    const menu_view_t v = gMenuState.view;

    if (v == MVIEW_ABOUT) {
        UI_DrawStatusBar("ABOUT", "K1-CW", false);
        UI_DisplayClear();
        UI_PrintStringSmallBold("K1-CW TRANSCEIVER", 2u, 126u, 0u);
        char buf[32];
        sprintf(buf, "VER: %s (%s)", Version, BuildCommit);
        GUI_DisplaySmallest(buf, 2u, 11u, false, true);
        sprintf(buf, "SLOT:%u  BANK:%u  CALL:%s",
                (unsigned)MB_GetRunningSlot(), (unsigned)MB_GetActiveBank(), gCwCfg.my_call);
        GUI_DisplaySmallest(buf, 2u, 19u, false, true);
        GUI_DisplaySmallest("PURE CW + M32/ALT2 SUITE", 2u, 28u, false, true);
        GUI_DisplaySmallest("HOLD MENU AT BOOT: MULTIBOOT", 2u, 36u, false, true);
        UI_DrawFooter("F+1:HUB F+2:MEM", "E:BACK");
        return;
    }

    if (v == MVIEW_TEXT_EDIT) {
        UI_DrawStatusBar(gMenuState.edit_mem_slot == 0xFFu ? "MY CALL" : "EDIT MEM", "TXT", false);
        UI_DisplayClear();
        char hdr[24];
        if (gMenuState.edit_mem_slot == 0xFFu)
            strcpy(hdr, "EDIT CALLSIGN:");
        else
            sprintf(hdr, "EDIT MEMORY M%u:", (unsigned)(gMenuState.edit_mem_slot + 1u));
        GUI_DisplaySmallest(hdr, 2u, 1u, false, true);

        /* Show up to 16 chars around cursor */
        const uint8_t off = (gMenuState.text_pos >= 14u) ? (uint8_t)(gMenuState.text_pos - 13u) : 0u;
        char vis[17];
        strncpy(vis, gMenuState.text_buf + off, 16u);
        vis[16] = '\0';
        UI_DrawBox(1u, 12u, 126u, 14u);
        UI_PrintStringSmallBold(vis, 4u, 0u, 2u);

        /* Highlight cursor char */
        const uint8_t cx = (uint8_t)(4u + (gMenuState.text_pos - off) * 7u);
        UI_DrawHLine(cx, 24u, 6u, true);

        GUI_DisplaySmallest("U/D:CHAR  *:NEXT  F:PREV", 2u, 31u, false, true);
        GUI_DisplaySmallest("0:SPACE   M:SAVE  E:QUIT", 2u, 39u, false, true);
        UI_DrawFooter("M:SAVE", "E:CANCEL");
        return;
    }

    if (v == MVIEW_SNAPSHOTS) {
        UI_DrawStatusBar("SNAPS", "M32", false);
        UI_DisplayClear();
        for (uint8_t i = 0u; i < CW_SNAP_COUNT; i++) {
            const cw_snapshot_t *sn = &gCwCfg.snapshots[i];
            char line[20];
            if (sn->valid)
                sprintf(line, "%u %.10s", (unsigned)(i + 1u), sn->name);
            else
                sprintf(line, "%u (empty)", (unsigned)(i + 1u));
            UI_PrintStringSmallNormal(line, 2u, 0u, i);
            if (sn->valid) {
                char r[8];
                sprintf(r, "%u/%u", (unsigned)sn->train.listen_wpm, (unsigned)sn->train.pace_wpm);
                GUI_DisplaySmallest(r, 102u, (uint8_t)(i * 8u + 1u), false, true);
            }
            if (i == gMenuState.cursor)
                UI_InvertRect(1u, (uint8_t)(i * 8u), 123u, 8u);
        }
        if (gMenuState.flash_ticks > 0u) {
            GUI_DisplaySmallest(gMenuState.status_flash, 2u, 38u, false, true);
            gMenuState.flash_ticks--;
        } else {
            char curinfo[32];
            sprintf(curinfo, "NOW:%s %u/%uW K%u",
                    kCourseNames[gCwCfg.train.course % CW_COURSE_COUNT],
                    (unsigned)gCwCfg.train.listen_wpm,
                    (unsigned)gCwCfg.train.pace_wpm,
                    (unsigned)gCwCfg.keyer.wpm);
            GUI_DisplaySmallest(curinfo, 2u, 38u, false, true);
        }
        UI_DrawFooter("M:LD *:SV F:DEL", "E:BACK");
        return;
    }

    /* Standard 2-level Category / Parameter List View */
    const char *title = "MENU";
    const char *sub   = "";
    if (v == MVIEW_CATS)              { title = "MENU";   sub = "MAIN"; }
    else if (v == MVIEW_TRAINER_HUB)  { title = "TRAIN";  sub = "NO RF"; }
    else if (v == MVIEW_TRAINER_OPTS) { title = "TR OPT"; sub = "M32"; }
    else if (v == MVIEW_KEYER_AUDIO)  { title = "KEYER";  sub = "AUDIO"; }
    else if (v == MVIEW_RADIO_SYS)    { title = "RADIO";  sub = "SYS"; }

    UI_DrawStatusBar(title, sub, false);
    UI_DisplayClear();

    const uint8_t total = view_item_count(v);
    const uint8_t vis   = gMenuState.editing ? 3u : 5u;
    uint8_t cur = gMenuState.cursor;
    if (cur >= total && total > 0u) cur = (uint8_t)(total - 1u);
    const uint8_t top = (cur >= vis) ? (uint8_t)(cur - vis + 1u) : 0u;

    for (uint8_t i = 0u; i < vis && (top + i) < total; i++) {
        const uint8_t idx = (uint8_t)(top + i);
        param_desc_t d;
        char vstr[14];
        describe_item(v, idx, &d, vstr);
        UI_PrintStringSmallNormal(d.label, 2u, 0u, i);
        if (vstr[0]) {
            const uint8_t vw = (uint8_t)(strlen(vstr) * 4u);
            GUI_DisplaySmallest(vstr, (uint8_t)(122u - vw), (uint8_t)(i * 8u + 1u), false, true);
        }
        if (idx == cur)
            UI_InvertRect(1u, (uint8_t)(i * 8u), 123u, 8u);
    }
    UI_DrawScrollbar(1u, (uint8_t)(vis * 8u - 1u), top, vis, total);

    /* Inline Value Slider / Editor Overlay when editing! */
    if (gMenuState.editing) {
        param_desc_t d;
        char vstr[14];
        describe_item(v, cur, &d, vstr);
        UI_FillRect(1u, 25u, 126u, 22u, false);
        UI_DrawBox(1u, 25u, 126u, 22u);
        GUI_DisplaySmallest(d.label, 5u, 29u, false, true);
        const uint8_t vw = (uint8_t)(strlen(vstr) * 7u);
        UI_PrintSmallAt(vstr, (uint8_t)(124u - vw), 28u, true, true);

        const int32_t span = d.max_v - d.min_v;
        const uint8_t pct  = (span > 0)
                           ? (uint8_t)(((gMenuState.edit_val - d.min_v) * 100) / span) : 0u;
        UI_DrawProgressBar(5u, 38u, 118u, 6u, pct);
        UI_DrawFooter("U/D:SET  M:OK", "E:CANCEL");
    } else if (gMenuState.flash_ticks > 0u) {
        gMenuState.flash_ticks--;
        UI_DrawFooter(gMenuState.status_flash, "E:BACK");
    } else {
        UI_DrawFooter(v == MVIEW_CATS ? "1-6/M:OPEN" : "M:SELECT/EDIT",
                      v == MVIEW_CATS ? "E:TRX" : "E:BACK");
    }
}

/* ---- Menu Key Handler --------------------------------------------------- */
void UI_MenuStartTextEdit(uint8_t mem_slot, menu_view_t return_view)
{
    gMenuState.parent_view   = return_view;
    gMenuState.view          = MVIEW_TEXT_EDIT;
    gMenuState.edit_mem_slot = mem_slot;
    gMenuState.text_pos      = 0u;
    if (mem_slot == 0xFFu) {
        gMenuState.text_cap = 11u;
        strncpy(gMenuState.text_buf, gCwCfg.my_call, 11u);
        gMenuState.text_buf[11] = '\0';
    } else {
        gMenuState.text_cap = CW_MEM_MAX_LEN - 1u;
        strncpy(gMenuState.text_buf, gCwCfg.memories[mem_slot], CW_MEM_MAX_LEN - 1u);
        gMenuState.text_buf[CW_MEM_MAX_LEN - 1u] = '\0';
    }
    if (gMenuState.text_buf[0] == '\0') {
        gMenuState.text_buf[0] = 'A';
        gMenuState.text_buf[1] = '\0';
    }
}

static void start_text_edit(uint8_t mem_slot)
{
    UI_MenuStartTextEdit(mem_slot, gMenuState.view);
}

menu_action_t UI_MenuHandleKey(KEY_Code_t key, bool long_press, uint8_t *arg_out)
{
    if (arg_out) *arg_out = 0u;
    const menu_view_t v = gMenuState.view;

    /* Text Editor keys */
    if (v == MVIEW_TEXT_EDIT) {
        const uint8_t cslen = (uint8_t)strlen(kEditCharset);
        if (key == KEY_EXIT) {
            const bool from_mem = (gMenuState.edit_mem_slot != 0xFFu);
            gMenuState.view = gMenuState.parent_view;
            return from_mem ? MACT_RETURN_MEMORIES : MACT_NONE;
        }
        if (key == KEY_MENU) {
            /* Trim trailing spaces and save */
            size_t len = strlen(gMenuState.text_buf);
            while (len > 0u && gMenuState.text_buf[len - 1u] == ' ')
                gMenuState.text_buf[--len] = '\0';
            const bool from_mem = (gMenuState.edit_mem_slot != 0xFFu);
            if (!from_mem) {
                if (len == 0u) strcpy(gMenuState.text_buf, "N0CALL");
                snprintf(gCwCfg.my_call, sizeof(gCwCfg.my_call), "%s", gMenuState.text_buf);
            } else {
                snprintf(gCwCfg.memories[gMenuState.edit_mem_slot], CW_MEM_MAX_LEN, "%s", gMenuState.text_buf);
            }
            (void)CW_StoreSaveSettings();
            gMenuState.view = gMenuState.parent_view;
            flash_msg("SAVED!");
            return from_mem ? MACT_RETURN_MEMORIES : MACT_NONE;
        }
        if (key == KEY_UP || key == KEY_DOWN) {
            char cur = gMenuState.text_buf[gMenuState.text_pos];
            int idx = 0;
            for (int i = 0; i < (int)cslen; i++) {
                if (kEditCharset[i] == cur) { idx = i; break; }
            }
            idx = (key == KEY_UP) ? ((idx + 1) % (int)cslen) : ((idx + (int)cslen - 1) % (int)cslen);
            gMenuState.text_buf[gMenuState.text_pos] = kEditCharset[idx];
            return MACT_NONE;
        }
        if (key == KEY_0) {
            gMenuState.text_buf[gMenuState.text_pos] = ' ';
            return MACT_NONE;
        }
        if (key == KEY_STAR) {
            if (gMenuState.text_pos + 1u < gMenuState.text_cap) {
                gMenuState.text_pos++;
                if (gMenuState.text_buf[gMenuState.text_pos] == '\0') {
                    gMenuState.text_buf[gMenuState.text_pos] = ' ';
                    gMenuState.text_buf[gMenuState.text_pos + 1u] = '\0';
                }
            }
            return MACT_NONE;
        }
        if (key == KEY_F) {
            if (gMenuState.text_pos > 0u)
                gMenuState.text_pos--;
            return MACT_NONE;
        }
        return MACT_NONE;
    }

    if (v == MVIEW_ABOUT) {
        if (key == KEY_EXIT || key == KEY_MENU)
            gMenuState.view = MVIEW_RADIO_SYS;
        return MACT_NONE;
    }

    if (v == MVIEW_SNAPSHOTS) {
        if (key == KEY_EXIT) {
            gMenuState.view   = MVIEW_TRAINER_HUB;
            gMenuState.cursor = gMenuState.saved_hub_cursor;
            return MACT_NONE;
        }
        if (key == KEY_UP) {
            gMenuState.cursor = (uint8_t)((gMenuState.cursor + CW_SNAP_COUNT - 1u) % CW_SNAP_COUNT);
            return MACT_NONE;
        }
        if (key == KEY_DOWN) {
            gMenuState.cursor = (uint8_t)((gMenuState.cursor + 1u) % CW_SNAP_COUNT);
            return MACT_NONE;
        }
        if (key == KEY_MENU) {
            if (CW_StoreRecallSnapshot(gMenuState.cursor))
                flash_msg("SNAPSHOT LOADED");
            else
                flash_msg("SLOT EMPTY");
            return MACT_RF_RECONFIG;
        }
        if (key == KEY_STAR) {
            char nm[10];
            sprintf(nm, "S%u %u/%uW", (unsigned)(gMenuState.cursor + 1u),
                    (unsigned)gCwCfg.train.listen_wpm, (unsigned)gCwCfg.train.pace_wpm);
            (void)CW_StoreSaveSnapshot(gMenuState.cursor, nm);
            flash_msg("SNAPSHOT SAVED");
            return MACT_NONE;
        }
        if (key == KEY_F) {
            (void)CW_StoreDeleteSnapshot(gMenuState.cursor);
            flash_msg("SNAPSHOT CLEARED");
            return MACT_NONE;
        }
        return MACT_NONE;
    }

    /* Inline Parameter Editing */
    if (gMenuState.editing) {
        if (key == KEY_UP || key == KEY_DOWN) {
            int32_t step = gMenuState.edit_step * (long_press ? 5 : 1);
            int32_t nv = gMenuState.edit_val + ((key == KEY_UP) ? step : -step);
            if (nv < gMenuState.edit_min) nv = gMenuState.edit_max;
            if (nv > gMenuState.edit_max) nv = gMenuState.edit_min;
            gMenuState.edit_val = nv;
            return apply_edit_value(v, gMenuState.cursor, nv);
        }
        if (key == KEY_MENU) {
            gMenuState.editing = false;
            (void)CW_StoreSaveSettings();
            if (v == MVIEW_TRAINER_OPTS && gMenuState.cursor == 0u) {
                (void)CW_StoreSaveProgress(); /* each course keeps its own score */
                (void)CW_StoreSaveLearn();
            } else if (v == MVIEW_TRAINER_OPTS && gMenuState.cursor >= 32u) {
                (void)CW_StoreSaveLearnCfg();
            }
            flash_msg("SAVED");
            return MACT_NONE;
        }
        if (key == KEY_EXIT) {
            gMenuState.editing = false;
            return MACT_NONE;
        }
        return MACT_NONE;
    }

    /* List Navigation */
    const uint8_t total = view_item_count(v);
    if (key == KEY_UP && total > 0u) {
        gMenuState.cursor = (uint8_t)((gMenuState.cursor + total - 1u) % total);
        gMenuState.confirm_cnt = 0u;
        return MACT_NONE;
    }
    if (key == KEY_DOWN && total > 0u) {
        gMenuState.cursor = (uint8_t)((gMenuState.cursor + 1u) % total);
        gMenuState.confirm_cnt = 0u;
        return MACT_NONE;
    }
    if (key == KEY_EXIT) {
        gMenuState.confirm_cnt = 0u;
        if (v == MVIEW_CATS)
            return MACT_RETURN_TRX;
        if (v == MVIEW_TRAINER_OPTS) {
            gMenuState.view   = MVIEW_TRAINER_HUB;
            gMenuState.cursor = gMenuState.saved_hub_cursor;
            return MACT_NONE;
        }
        gMenuState.view   = MVIEW_CATS;
        gMenuState.cursor = gMenuState.saved_cat_cursor;
        return MACT_NONE;
    }

    /* Direct digit shortcut on Level 0 Categories (1..6) */
    if (v == MVIEW_CATS && key >= KEY_1 && key <= KEY_6) {
        gMenuState.cursor = (uint8_t)(key - KEY_1);
        key = KEY_MENU;
    }

    if (key != KEY_MENU)
        return MACT_NONE;

    /* MENU pressed: open submenu, launch activity, run action, or start inline edit */
    if (v == MVIEW_CATS) {
        gMenuState.saved_cat_cursor = gMenuState.cursor;
        switch (gMenuState.cursor) {
            case 0: return MACT_RETURN_TRX;
            case 1: if (arg_out) *arg_out = MT_MODE_GUIDED; return MACT_LAUNCH_TRAINER;
            case 2: gMenuState.view = MVIEW_TRAINER_HUB; gMenuState.cursor = 0u; return MACT_NONE;
            case 3: return MACT_OPEN_STATS;
            case 4: gMenuState.view = MVIEW_KEYER_AUDIO; gMenuState.cursor = 0u; return MACT_NONE;
            case 5: gMenuState.view = MVIEW_RADIO_SYS;   gMenuState.cursor = 0u; return MACT_NONE;
            default: return MACT_NONE;
        }
    }

    if (v == MVIEW_TRAINER_HUB) {
        gMenuState.saved_hub_cursor = gMenuState.cursor;
        switch (gMenuState.cursor) {
            case 0:  if (arg_out) *arg_out = MT_MODE_TODAY;        return MACT_LAUNCH_TRAINER;
            case 1:  if (arg_out) *arg_out = MT_MODE_KOCH_LEARN;   return MACT_LAUNCH_TRAINER;
            case 2:  if (arg_out) *arg_out = MT_MODE_KOCH_PREVIEW; return MACT_LAUNCH_TRAINER;
            case 3:  if (arg_out) *arg_out = MT_MODE_KOCH_GEN;     return MACT_LAUNCH_TRAINER;
            case 4:  if (arg_out) *arg_out = MT_MODE_KOCH_ECHO;    return MACT_LAUNCH_TRAINER;
            case 5:  if (arg_out) *arg_out = MT_MODE_ECHO;         return MACT_LAUNCH_TRAINER;
            case 6:  if (arg_out) *arg_out = MT_MODE_GEN;          return MACT_LAUNCH_TRAINER;
            case 7:  return MACT_LAUNCH_QSOBOT;
            case 8:  if (arg_out) *arg_out = MT_MODE_FREE;         return MACT_LAUNCH_TRAINER;
            case 9:  if (arg_out) *arg_out = MT_MODE_PADDLE;       return MACT_LAUNCH_TRAINER;
            case 10: gMenuState.view = MVIEW_TRAINER_OPTS; gMenuState.cursor = 0u; return MACT_NONE;
            case 11: gMenuState.view = MVIEW_SNAPSHOTS;    gMenuState.cursor = 0u; return MACT_NONE;
            default: return MACT_NONE;
        }
    }

    param_desc_t d;
    char tmp[14];
    describe_item(v, gMenuState.cursor, &d, tmp);

    if (d.is_action) {
        if (v == MVIEW_KEYER_AUDIO && gMenuState.cursor == 4u) {
            /* Pro Enhanced Curtis B preset (crisp zero-bite 40/40 + 2/8 latency) */
            gCwCfg.keyer.mode            = CWK_IAMBIC_B;
            gCwCfg.keyer.curtis_dit_pct  = 40u;
            gCwCfg.keyer.curtis_dah_pct  = 40u;
            gCwCfg.keyer.weight_pct      = 50u;
            gCwCfg.keyer.acs_dits        = 0u;
            gCwCfg.keyer.latency_eighths = 2u;
            (void)CW_StoreSaveSettings();
            flash_msg("PRO CURTIS B SET");
            return MACT_NONE;
        }
        if (v == MVIEW_KEYER_AUDIO && gMenuState.cursor == 5u) {
            /* Classic Curtis B preset */
            gCwCfg.keyer.mode            = CWK_IAMBIC_B;
            gCwCfg.keyer.curtis_dit_pct  = 0u;
            gCwCfg.keyer.curtis_dah_pct  = 0u;
            gCwCfg.keyer.weight_pct      = 50u;
            gCwCfg.keyer.acs_dits        = 0u;
            gCwCfg.keyer.latency_eighths = 0u;
            (void)CW_StoreSaveSettings();
            flash_msg("CLASSIC B SET");
            return MACT_NONE;
        }
        if (v == MVIEW_KEYER_AUDIO && gMenuState.cursor == 16u) {
            return MACT_SPOT_TONE;
        }
        if (v == MVIEW_RADIO_SYS) {
            if (gMenuState.cursor == 0u)  { return MACT_OPEN_TUNER; }
            if (gMenuState.cursor == 10u) { start_text_edit(0xFFu); return MACT_NONE; }
            if (gMenuState.cursor == 11u) { return MACT_OPEN_MEMORIES; }
            if (gMenuState.cursor == 12u) { return MACT_OPEN_CHANNELS; }
            if (gMenuState.cursor == 18u) { return MACT_TOGGLE_FLASHLIGHT; }
            if (gMenuState.cursor == 19u) {
                if (gMenuState.confirm_cnt == 0u) {
                    gMenuState.confirm_cnt = 1u;
                    flash_msg("PRESS M AGAIN:WIPE");
                } else {
                    gMenuState.confirm_cnt = 0u;
                    CW_StoreResetProgress();
                    flash_msg("PROGRESS WIPED");
                }
                return MACT_NONE;
            }
            if (gMenuState.cursor == 20u) {
                if (gMenuState.confirm_cnt == 0u) {
                    gMenuState.confirm_cnt = 1u;
                    flash_msg("PRESS M AGAIN:RST");
                } else {
                    gMenuState.confirm_cnt = 0u;
                    CW_StoreFactoryReset();
                    flash_msg("FACTORY RESET");
                    return MACT_RF_RECONFIG;
                }
                return MACT_NONE;
            }
            if (gMenuState.cursor == 21u) {
                gMenuState.view = MVIEW_ABOUT;
                return MACT_NONE;
            }
        }
        return MACT_NONE;
    }

    /* Start inline editing of the selected parameter */
    gMenuState.editing   = true;
    gMenuState.edit_val  = d.val;
    gMenuState.edit_min  = d.min_v;
    gMenuState.edit_max  = d.max_v;
    gMenuState.edit_step = d.step ? d.step : 1;
    return MACT_NONE;
}
