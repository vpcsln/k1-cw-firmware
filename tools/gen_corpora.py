#!/usr/bin/env python3
"""Generate App/trainer/cw_corpora.h and App/trainer/cw_corpora.c in FW_ASSETS
from the Morserino-32 word, abbreviation, callsign prefix, and QSO content
sources plus Alt2 v9.00 Koch curricula and Guided Course VM steps."""

import argparse
import os
import re
import sys

M32_BASE = ""                    # <Morserino-32 checkout>/Software/src, set in main()
OUT_DIR  = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "App", "trainer")


def parse_string_list(path, max_len=14):
    with open(path, "r", encoding="utf-8", errors="ignore") as f:
        text = f.read()
    raw = re.findall(r'"([a-zA-Z0-9]+)"', text)
    seen = set()
    out = []
    for w in raw:
        w = w.upper()
        if 1 <= len(w) <= max_len and w not in seen:
            seen.add(w)
            out.append(w)
    return out


def parse_callsign_prefixes(path, limit=180):
    with open(path, "r", encoding="utf-8", errors="ignore") as f:
        text = f.read()
    # Match lines like: {"2E",   0x01, 14, 136, 1, {0x2F, ...}},
    pat = re.compile(
        r'\{\s*"([a-zA-Z0-9]+)"\s*,\s*0x([0-9A-Fa-f]+)\s*,\s*(\d+)\s*,\s*(\d+)\s*,'
    )
    entries = []
    seen = set()
    for m in pat.finditer(text):
        pfx = m.group(1).upper()
        cont = int(m.group(2), 16)
        zone = int(m.group(3))
        wt = int(m.group(4))
        if len(pfx) <= 3 and (cont & 0x3F) and pfx not in seen:
            seen.add(pfx)
            entries.append((pfx, cont & 0x3F, zone, wt))
    # Sort by weight descending, ensure every continent is well represented
    entries.sort(key=lambda e: (-e[3], e[0]))
    selected = []
    used = set()
    # First take top 15 per continent so regional filter always has great variety
    for c_bit in (0x01, 0x02, 0x04, 0x08, 0x10, 0x20):
        cnt = 0
        for e in entries:
            if e[1] == c_bit and e[0] not in used:
                selected.append(e)
                used.add(e[0])
                cnt += 1
                if cnt >= 18:
                    break
    # Fill remainder with highest-weight global prefixes
    for e in entries:
        if len(selected) >= limit:
            break
        if e[0] not in used:
            selected.append(e)
            used.add(e[0])
    return selected


def pack_words(words):
    """Pack words as length-prefixed uppercase ASCII bytes: [len][chars...]."""
    buf = bytearray()
    offsets = []
    for w in words:
        offsets.append(len(buf))
        buf.append(len(w))
        buf.extend(w.encode("ascii"))
    return bytes(buf), offsets


def c_bytes(data, cols=16):
    lines = []
    for i in range(0, len(data), cols):
        chunk = data[i:i + cols]
        lines.append("    " + ", ".join(f"0x{b:02X}u" for b in chunk) + ",")
    return "\n".join(lines)


def main():
    global M32_BASE, OUT_DIR
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("morserino", help="checkout of https://github.com/oe1wkl/Morserino-32")
    ap.add_argument("--out", default=OUT_DIR, help="output folder (default: App/trainer)")
    args = ap.parse_args()
    M32_BASE, OUT_DIR = os.path.join(args.morserino, "Software", "src"), args.out
    if not os.path.isdir(M32_BASE):
        sys.exit(f"{M32_BASE} not found: is this a Morserino-32 checkout?")

    os.makedirs(OUT_DIR, exist_ok=True)

    # 1. Morserino-32 CW Abbreviations (245 unique)
    abbrevs = parse_string_list(os.path.join(M32_BASE, "Version 6 and newer/abbrev.h"), max_len=10)
    # Sort shortest-first (actually longest-first is handy too, let's sort by length ascending)
    abbrevs.sort(key=lambda w: (len(w), w))
    abbr_blob, abbr_offs = pack_words(abbrevs)

    # 2. Morserino-32 Common English Words (373 words + key early-Koch short words)
    words = parse_string_list(os.path.join(M32_BASE, "Version 5/english_words.h"), max_len=13)
    extra_early = [
        "AT", "AM", "AS", "AN", "IN", "IS", "IT", "IF", "ON", "OR", "OF", "TO", "UP", "US", "SO", "NO", "GO", "DO", "ME", "MY", "WE", "HE", "BE",
        "ARE", "ART", "ARM", "AIR", "ALL", "ASK", "ATE", "EAR", "EAT", "ERA", "MAP", "MAT", "MAN", "MET", "NET", "NOT", "NOW", "NUT", "OAR", "OAT",
        "ONE", "OUR", "OUT", "PAN", "PAT", "PEN", "PET", "PIN", "PIT", "POT", "PUT", "RAN", "RAT", "RAW", "RED", "RIM", "RIP", "ROW", "RUN", "SAT",
        "SAW", "SEA", "SET", "SIT", "SUN", "TAN", "TAP", "TAR", "TEA", "TEN", "TIE", "TIN", "TIP", "TOE", "TON", "TOP", "TOW", "TRY", "TUB", "TWO",
        "USE", "WAR", "WAS", "WAY", "WET", "WHO", "WHY", "WIN", "WIT", "WON", "ARM", "ARK", "SUM", "RUM", "RAM", "MAR", "MUM", "RUT", "TAR", "KRA",
        "MARK", "MASK", "MARS", "MAST", "PART", "PAST", "STAR", "STOP", "SPOT", "PORT", "POST", "PLOT", "SALT", "LAST", "LIST", "LOST", "LOTS",
        "RATE", "LATE", "TALE", "TALL", "TALK", "WALK", "WALL", "WARM", "WARN", "WAIT", "WANT", "WASP", "WRAP", "TRAP", "TRIP", "TRIM", "TRUE",
    ]
    seen_w = set(words)
    for w in extra_early:
        if w not in seen_w:
            words.append(w)
            seen_w.add(w)
    words.sort(key=lambda w: (len(w), w))
    word_blob, word_offs = pack_words(words)

    # 3. Callsign prefixes (180 weighted prefixes across all continents)
    prefixes = parse_callsign_prefixes(os.path.join(M32_BASE, "Version 6 and newer/callsign_prefixes.h"), limit=180)

    # 4. QSO Content pools (direct from Morserino-32 qso_content.h)
    qso_names = [
        ("JOHN", 0x2B), ("MIKE", 0x2B), ("DAVE", 0x2B), ("PETER", 0x2B),
        ("BOB", 0x22), ("TOM", 0x23), ("JAMES", 0x23), ("MARK", 0x23),
        ("TIM", 0x23), ("STEVE", 0x23), ("ALEX", 0x23), ("PAT", 0x03),
        ("KEN", 0x22), ("BILL", 0x22), ("JIM", 0x22), ("ANNA", 0x0B),
        ("HANS", 0x01), ("WERNER", 0x01), ("SVEN", 0x01), ("LARS", 0x01),
        ("ERIK", 0x01), ("JAN", 0x01), ("OLEG", 0x01), ("PAVEL", 0x01),
        ("HIRO", 0x10), ("YUKI", 0x10), ("KENJI", 0x10), ("TAK", 0x10),
        ("LEO", 0x05), ("LUIS", 0x05), ("PEDRO", 0x05), ("CARLOS", 0x05),
        ("JUAN", 0x05), ("ANDRE", 0x0D), ("ED", 0x02), ("RAY", 0x02),
    ]
    qso_qths = [
        ("VIENNA", 0x01), ("LONDON", 0x01), ("BERLIN", 0x01), ("ROME", 0x01),
        ("MADRID", 0x01), ("OSLO", 0x01), ("PRAGUE", 0x01), ("PARIS", 0x01),
        ("BERN", 0x01), ("WARSAW", 0x01), ("DUBLIN", 0x01), ("ZURICH", 0x01),
        ("ATHENS", 0x01), ("LISBON", 0x01), ("AACHEN", 0x01), ("MUNICH", 0x01),
        ("DENVER", 0x02), ("BOSTON", 0x02), ("DALLAS", 0x02), ("MIAMI", 0x02),
        ("OTTAWA", 0x02), ("TORONTO", 0x02), ("CHICAGO", 0x02), ("SEATTLE", 0x02),
        ("TOKYO", 0x10), ("OSAKA", 0x10), ("SEOUL", 0x10), ("MANILA", 0x10),
        ("SYDNEY", 0x20), ("PERTH", 0x20), ("AUCKLAND", 0x20),
        ("RIO", 0x04), ("LIMA", 0x04), ("BOGOTA", 0x04), ("SANTIAGO", 0x04),
        ("CAIRO", 0x08), ("NAIROBI", 0x08), ("CAPETOWN", 0x08), ("TUNIS", 0x08),
    ]
    qso_rigs = [
        "K1", "IC7300", "KX3", "KX2", "QMX", "QCX", "FT817", "IC705",
        "TS590", "FTDX10", "K3", "K4", "MTR", "FT710", "HOMEBREW", "TS850",
    ]
    qso_ants = [
        "DIPOLE", "EFHW", "VERT", "YAGI", "GP", "LOOP", "INVV", "SLOPER",
        "MAGLOOP", "JPOLE", "DELTA", "ENDFED",
    ]
    qso_wxs = [
        "SUNNY", "CLOUDY", "RAIN", "CLEAR", "WINDY", "COLD", "WARM", "MILD",
        "FOG", "SNOW", "BREEZY", "STORM",
    ]
    qso_sota = [
        ("OE/AT-001", 0x01), ("DL/AL-001", 0x01), ("DL/BW-021", 0x01),
        ("G/LD-001", 0x01), ("F/VO-001", 0x01), ("HB/VS-001", 0x01),
        ("W6/SS-001", 0x02), ("W4/CM-005", 0x02), ("VE7/VC-001", 0x02),
        ("JA/NN-001", 0x10), ("HL/GD-001", 0x10), ("VK1/AC-014", 0x20),
        ("ZL1/WK-001", 0x20), ("LU/IC-001", 0x04), ("ZS/WC-001", 0x08),
    ]
    qso_pota = [
        ("DL-0021", 0x01), ("OE-0012", 0x01), ("G-0001", 0x01), ("F-1002", 0x01),
        ("US-0001", 0x02), ("US-1234", 0x02), ("VE-0099", 0x02),
        ("JA-0007", 0x10), ("VK-0042", 0x20), ("ZL-0004", 0x20),
        ("LU-0001", 0x04), ("ZS-0007", 0x08),
    ]

    # Write cw_corpora.h
    h_content = f"""#ifndef TRAINER_CW_CORPORA_H
#define TRAINER_CW_CORPORA_H

#include <stdbool.h>
#include <stdint.h>

#define CW_COURSE_M32     0u
#define CW_COURSE_LCWO    1u
#define CW_COURSE_CWA     2u
#define CW_COURSE_LICW    3u
#define CW_COURSE_CUSTOM  4u
#define CW_COURSE_COUNT   5u

#define CONT_EU  0x01u
#define CONT_NA  0x02u
#define CONT_SA  0x04u
#define CONT_AF  0x08u
#define CONT_AS  0x10u
#define CONT_OC  0x20u
#define CONT_ALL 0x3Fu

#define CW_ABBR_COUNT     {len(abbrevs)}u
#define CW_WORD_COUNT     {len(words)}u
#define CW_PREFIX_COUNT   {len(prefixes)}u
#define CW_QSO_NAME_COUNT {len(qso_names)}u
#define CW_QSO_QTH_COUNT  {len(qso_qths)}u
#define CW_QSO_RIG_COUNT  {len(qso_rigs)}u
#define CW_QSO_ANT_COUNT  {len(qso_ants)}u
#define CW_QSO_WX_COUNT   {len(qso_wxs)}u
#define CW_QSO_SOTA_COUNT {len(qso_sota)}u
#define CW_QSO_POTA_COUNT {len(qso_pota)}u

typedef struct {{
    char    pfx[4];
    uint8_t cont;
    uint8_t zone;
    uint8_t weight;
}} cw_prefix_t;

typedef struct {{
    char    text[11];
    uint8_t cont;
}} cw_qso_item_t;

/* Built-in Koch course loader (applies LICW carousel rotation when course == CW_COURSE_LICW).
 * Writes symbol tokens (from MORSE_FromCourseChar) into out[0..len-1], returns count (<= 51).
 * Also outputs lesson_min, lesson_max, and 64-bit stop mask (bit k = lesson k+1 is a valid stop). */
uint8_t CW_CorporaLoadCourse(uint8_t course, uint8_t licw_carousel,
                             const uint8_t *custom_syms, uint8_t custom_len,
                             uint8_t *out_syms, uint8_t *lesson_min,
                             uint8_t *lesson_max, uint64_t *stop_mask);

/* Next valid lesson stop >= target (and <= max_l), or stop before cur. */
uint8_t CW_CorporaNextStop(uint8_t target, uint8_t max_l, uint64_t stop_mask);
uint8_t CW_CorporaPrevStop(uint8_t cur, uint8_t min_l, uint64_t stop_mask);

/* Read single word or abbreviation by index (0..count-1). Returns length. */
uint8_t CW_CorporaGetWord(uint16_t idx, char *dst, uint8_t cap);
uint8_t CW_CorporaGetAbbrev(uint16_t idx, char *dst, uint8_t cap);

/* Pick random English word or CW abbreviation matching allowed_mask (51-bit symbol mask)
 * and length limits [min_len, max_len]. Returns length (0 if none match). */
uint8_t CW_CorporaPickWord(uint64_t allowed_mask, uint8_t min_len, uint8_t max_len,
                           uint32_t *rng, char *dst, uint8_t cap);
uint8_t CW_CorporaPickAbbrev(uint64_t allowed_mask, uint8_t min_len, uint8_t max_len,
                             uint32_t *rng, char *dst, uint8_t cap);

/* Generate realistic international callsign or prefix (Morserino-32 weighted prefix algorithm).
 * region: 0=All, 1=EU, 2=NA, 3=SA, 4=AF, 5=AS, 6=OC, 7=VK/ZL.
 * max_len: 0=Unlimited, else 3..6.
 * Outputs continent mask and CQ zone if non-NULL. Returns length. */
uint8_t CW_CorporaGenCall(uint8_t region, uint8_t max_len, bool prefix_only,
                          uint32_t *rng, char *dst, uint8_t cap,
                          uint8_t *out_cont, uint8_t *out_zone);

/* QSO Bot content pickers (continent-matched). */
uint8_t CW_CorporaPickName(uint8_t cont, uint32_t *rng, char *dst, uint8_t cap);
uint8_t CW_CorporaPickQth(uint8_t cont, uint32_t *rng, char *dst, uint8_t cap);
uint8_t CW_CorporaPickRig(uint32_t *rng, char *dst, uint8_t cap);
uint8_t CW_CorporaPickAnt(uint32_t *rng, char *dst, uint8_t cap);
uint8_t CW_CorporaPickWx(uint32_t *rng, char *dst, uint8_t cap);
uint8_t CW_CorporaPickSota(uint8_t cont, uint32_t *rng, char *dst, uint8_t cap);
uint8_t CW_CorporaPickPota(uint8_t cont, uint32_t *rng, char *dst, uint8_t cap);

/* Default built-in practice text for File Player first boot. */
uint16_t CW_CorporaGetDefaultFileText(char *dst, uint16_t cap);

/* Fast xorshift32 PRNG */
uint32_t CW_RngNext(uint32_t *state);

#endif
"""

    def fmt_qso_items(items):
        lines = []
        for s, c in items:
            lines.append(f'    {{ "{s}", 0x{c:02X}u }},')
        return "\n".join(lines)

    def fmt_fixed_strs(items, width=10):
        lines = []
        for s in items:
            lines.append(f'    "{s}",')
        return "\n".join(lines)

    def fmt_prefixes(pfxs):
        lines = []
        for p, c, z, w in pfxs:
            lines.append(f'    {{ "{p}", 0x{c:02X}u, {z}u, {w}u }},')
        return "\n".join(lines)

    def fmt_u16_arr(vals, cols=12):
        lines = []
        for i in range(0, len(vals), cols):
            chunk = vals[i:i + cols]
            lines.append("    " + ", ".join(f"{v}u" for v in chunk) + ",")
        return "\n".join(lines)

    default_file_text = (
        "VVV <KA> CQ CQ CQ DE DL1CW DL1CW PSE K <P> "
        "DE OE1WKL OE1WKL <KN> <P> "
        "R GM DR OM TNX FER CALL = UR RST 599 599 = NAME IS WILLI QTH VIENNA = HW? <AR> <KN> <P> "
        "FB WILLI UR 579 IN AACHEN = RIG IS UV K1 QRP 2W ANT DIPOLE = WX SUNNY 20C <BT> "
        "TNX FER NICE QSO HPE CUAGN 73 <SK> TU E E"
    )

    c_content = f"""/* Auto-generated by tools/gen_corpora.py — all large tables reside in FW_ASSETS. */
#include "trainer/cw_corpora.h"
#include "cw/morse_tables.h"

#include <string.h>

#ifdef ENABLE_FEAT_F4HWN_FW_ASSETS
#include "fw_assets.h"
#else
#define FW_ASSET
static inline void FW_ASSETS_Read(const void *src, void *dst, uint32_t len)
{{
    memcpy(dst, src, len);
}}
#endif

/* ---- Built-in Koch curricula (Morserino-32 / Alt2 v9.00 exact orders) ---- */
static const char kCourseStr[4][52] FW_ASSET = {{
    "mkrsuaptlowi.njef0yv,g5/q9zh38b?427c1d6x-=K+SNAEB@:", /* M32 (51) */
    "kmuresnaptlwi.jz=foy,vg5/q92h38b?47c1d60x-K+ASNEB@:", /* LCWO (51) */
    "teanois14rhdl25ucmw36?fy,pgq79/bv+kj80=xzBK.-ASNE@:", /* CWA (51) */
    "reatinpgslcdhofuwbkmy59,qxv73?+K=16.zj/28B40-ASNE@:", /* LICW base (44 active) */
}};

/* Lesson stop masks: bit (k-1) set means k chars is a valid lesson stop. */
static const uint64_t kCourseStops[4] = {{
    0x0007FFFFFFFFFFFFULL & ~1ULL, /* M32: 2..51 (+1) */
    0x0007FFFFFFFFFFFFULL & ~1ULL, /* LCWO: 2..51 (+1) */
    /* CWA official session stops: 4,9,15,17,22,25,31,34,39,44..51 */
    (1ULL<<3)|(1ULL<<8)|(1ULL<<14)|(1ULL<<16)|(1ULL<<21)|(1ULL<<24)|(1ULL<<30)|(1ULL<<33)|(1ULL<<38)|
    (0xFFULL << 43),
    /* LICW 3-char stops: 3,6,9,12,15,18,21,24,27,30,33,36,39,42,44 */
    (1ULL<<2)|(1ULL<<5)|(1ULL<<8)|(1ULL<<11)|(1ULL<<14)|(1ULL<<17)|(1ULL<<20)|(1ULL<<23)|
    (1ULL<<26)|(1ULL<<29)|(1ULL<<32)|(1ULL<<35)|(1ULL<<38)|(1ULL<<41)|(1ULL<<43),
}};

/* ---- Packed Morserino-32 CW Abbreviations ({len(abbrevs)} items, {len(abbr_blob)} B) ---- */
static const uint8_t kAbbrBlob[{len(abbr_blob)}] FW_ASSET = {{
{c_bytes(abbr_blob)}
}};

static const uint16_t kAbbrOff[{len(abbr_offs)}] FW_ASSET = {{
{fmt_u16_arr(abbr_offs)}
}};

/* ---- Packed Common English Words ({len(words)} items, {len(word_blob)} B) ---- */
static const uint8_t kWordBlob[{len(word_blob)}] FW_ASSET = {{
{c_bytes(word_blob)}
}};

static const uint16_t kWordOff[{len(word_offs)}] FW_ASSET = {{
{fmt_u16_arr(word_offs)}
}};

/* ---- Weighted International Callsign Prefixes ({len(prefixes)} entries) ---- */
static const cw_prefix_t kPrefixes[CW_PREFIX_COUNT] FW_ASSET = {{
{fmt_prefixes(prefixes)}
}};

/* ---- QSO Bot Content Pools (Morserino-32 qso_content.h) ---- */
static const cw_qso_item_t kQsoNames[CW_QSO_NAME_COUNT] FW_ASSET = {{
{fmt_qso_items(qso_names)}
}};

static const cw_qso_item_t kQsoQths[CW_QSO_QTH_COUNT] FW_ASSET = {{
{fmt_qso_items(qso_qths)}
}};

static const char kQsoRigs[CW_QSO_RIG_COUNT][10] FW_ASSET = {{
{fmt_fixed_strs(qso_rigs)}
}};

static const char kQsoAnts[CW_QSO_ANT_COUNT][10] FW_ASSET = {{
{fmt_fixed_strs(qso_ants)}
}};

static const char kQsoWxs[CW_QSO_WX_COUNT][10] FW_ASSET = {{
{fmt_fixed_strs(qso_wxs)}
}};

static const cw_qso_item_t kQsoSota[CW_QSO_SOTA_COUNT] FW_ASSET = {{
{fmt_qso_items(qso_sota)}
}};

static const cw_qso_item_t kQsoPota[CW_QSO_POTA_COUNT] FW_ASSET = {{
{fmt_qso_items(qso_pota)}
}};

static const char kDefaultFileText[] FW_ASSET =
    "{default_file_text}";

/* ---- Fast xorshift32 PRNG ---- */
uint32_t CW_RngNext(uint32_t *state)
{{
    uint32_t x = *state;
    if (x == 0u) x = 0xA53C9E21u;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *state = x;
    return x;
}}

static uint32_t rng_range(uint32_t *rng, uint32_t n)
{{
    return (n > 1u) ? (CW_RngNext(rng) % n) : 0u;
}}

/* ---- Koch Course Loader ---- */
static void rotate_slice(uint8_t *buf, uint8_t start, uint8_t len, uint8_t shift)
{{
    if (len == 0u) return;
    shift = (uint8_t)(shift % len);
    if (shift == 0u) return;
    uint8_t tmp[52];
    for (uint8_t i = 0u; i < len; i++)
        tmp[i] = buf[start + ((i + shift) % len)];
    memcpy(buf + start, tmp, len);
}}

uint8_t CW_CorporaLoadCourse(uint8_t course, uint8_t licw_carousel,
                             const uint8_t *custom_syms, uint8_t custom_len,
                             uint8_t *out_syms, uint8_t *lesson_min,
                             uint8_t *lesson_max, uint64_t *stop_mask)
{{
    if (course == CW_COURSE_CUSTOM && custom_syms && custom_len >= 2u) {{
        uint8_t n = (custom_len > MORSE_SYMBOLS) ? MORSE_SYMBOLS : custom_len;
        memcpy(out_syms, custom_syms, n);
        if (lesson_min) *lesson_min = 2u;
        if (lesson_max) *lesson_max = n;
        if (stop_mask)  *stop_mask  = (((n >= 64u) ? ~0ULL : ((1ULL << n) - 1ULL)) & ~1ULL);
        return n;
    }}
    if (course >= 4u)
        course = CW_COURSE_M32;

    char raw[52];
    FW_ASSETS_Read(kCourseStr[course], raw, sizeof(raw));
    uint8_t n = 0u;
    for (uint8_t i = 0u; i < MORSE_SYMBOLS && raw[i] != '\\0'; i++) {{
        uint8_t sym = MORSE_FromCourseChar(raw[i]);
        if (sym != 0u)
            out_syms[n++] = sym;
    }}

    uint8_t lmin = 2u;
    uint8_t lmax = n;
    if (course == CW_COURSE_CWA) {{
        lmin = 4u;
    }} else if (course == CW_COURSE_LICW) {{
        if (licw_carousel > 13u) licw_carousel = 0u;
        if (licw_carousel < 6u) {{
            rotate_slice(out_syms, 0u, 18u, (uint8_t)(3u * licw_carousel));
            lmin = 3u;
            lmax = 18u;
        }} else {{
            rotate_slice(out_syms, 18u, 26u, (uint8_t)(3u * licw_carousel - 18u));
            lmin = 21u;
            lmax = 44u;
        }}
    }}

    if (lesson_min) *lesson_min = lmin;
    if (lesson_max) *lesson_max = lmax;
    if (stop_mask)  *stop_mask  = kCourseStops[course];
    return lmax;
}}

uint8_t CW_CorporaNextStop(uint8_t target, uint8_t max_l, uint64_t stop_mask)
{{
    if (target < 2u) target = 2u;
    if (target >= max_l) return max_l;
    for (uint8_t l = target; l <= max_l; l++) {{
        if ((stop_mask >> (l - 1u)) & 1ULL)
            return l;
    }}
    return max_l;
}}

uint8_t CW_CorporaPrevStop(uint8_t cur, uint8_t min_l, uint64_t stop_mask)
{{
    if (cur <= min_l) return min_l;
    for (int l = (int)cur - 1; l >= (int)min_l; l--) {{
        if ((stop_mask >> (uint8_t)(l - 1)) & 1ULL)
            return (uint8_t)l;
    }}
    return min_l;
}}

/* ---- Packed String Readers ---- */
static uint8_t read_packed(const uint8_t *blob, const uint16_t *offs, uint16_t idx,
                           char *dst, uint8_t cap)
{{
    uint16_t off = 0u;
    FW_ASSETS_Read(&offs[idx], &off, sizeof(off));
    uint8_t len = 0u;
    FW_ASSETS_Read(&blob[off], &len, 1u);
    if (len >= cap)
        len = (uint8_t)(cap - 1u);
    if (len > 0u)
        FW_ASSETS_Read(&blob[off + 1u], dst, len);
    dst[len] = '\\0';
    return len;
}}

uint8_t CW_CorporaGetWord(uint16_t idx, char *dst, uint8_t cap)
{{
    if (idx >= CW_WORD_COUNT || !dst || cap < 2u) return 0u;
    return read_packed(kWordBlob, kWordOff, idx, dst, cap);
}}

uint8_t CW_CorporaGetAbbrev(uint16_t idx, char *dst, uint8_t cap)
{{
    if (idx >= CW_ABBR_COUNT || !dst || cap < 2u) return 0u;
    return read_packed(kAbbrBlob, kAbbrOff, idx, dst, cap);
}}

static bool word_fits_mask(const char *w, uint8_t len, uint64_t mask)
{{
    for (uint8_t i = 0u; i < len; i++) {{
        const int8_t idx = MORSE_Index((uint8_t)w[i]);
        if (idx < 0 || !((mask >> (uint8_t)idx) & 1ULL))
            return false;
    }}
    return true;
}}

static uint8_t pick_from_pool(const uint8_t *blob, const uint16_t *offs, uint16_t count,
                              uint64_t allowed_mask, uint8_t min_len, uint8_t max_len,
                              uint32_t *rng, char *dst, uint8_t cap)
{{
    if (max_len == 0u) max_len = 16u;
    if (min_len == 0u) min_len = 1u;
    /* Reservoir sampling in one pass over FW_ASSETS — zero extra RAM! */
    uint16_t matches = 0u;
    uint16_t chosen  = 0u;
    char tmp[16];
    for (uint16_t i = 0u; i < count; i++) {{
        const uint8_t len = read_packed(blob, offs, i, tmp, sizeof(tmp));
        if (len < min_len || len > max_len)
            continue;
        if (allowed_mask != ~0ULL && !word_fits_mask(tmp, len, allowed_mask))
            continue;
        matches++;
        if (rng_range(rng, matches) == 0u)
            chosen = i;
    }}
    if (matches == 0u)
        return 0u;
    return read_packed(blob, offs, chosen, dst, cap);
}}

uint8_t CW_CorporaPickWord(uint64_t allowed_mask, uint8_t min_len, uint8_t max_len,
                           uint32_t *rng, char *dst, uint8_t cap)
{{
    uint8_t n = pick_from_pool(kWordBlob, kWordOff, CW_WORD_COUNT,
                               allowed_mask, min_len, max_len, rng, dst, cap);
    if (n == 0u && min_len > 1u)
        n = pick_from_pool(kWordBlob, kWordOff, CW_WORD_COUNT,
                           allowed_mask, 1u, max_len, rng, dst, cap);
    return n;
}}

uint8_t CW_CorporaPickAbbrev(uint64_t allowed_mask, uint8_t min_len, uint8_t max_len,
                             uint32_t *rng, char *dst, uint8_t cap)
{{
    return pick_from_pool(kAbbrBlob, kAbbrOff, CW_ABBR_COUNT,
                          allowed_mask, min_len, max_len, rng, dst, cap);
}}

/* ---- Weighted International Callsign & Prefix Generator ---- */
uint8_t CW_CorporaGenCall(uint8_t region, uint8_t max_len, bool prefix_only,
                          uint32_t *rng, char *dst, uint8_t cap,
                          uint8_t *out_cont, uint8_t *out_zone)
{{
    if (!dst || cap < 6u) return 0u;
    uint8_t pos = 0u;
    uint8_t cont = CONT_EU;
    uint8_t zone = 14u;

    /* Special VK/ZL mode (region == 7, Morserino-32 v6+) */
    if (region == 7u) {{
        const bool is_vk = (rng_range(rng, 100u) < 85u);
        dst[pos++] = is_vk ? 'V' : 'Z';
        dst[pos++] = is_vk ? 'K' : 'L';
        dst[pos++] = (char)('0' + (is_vk ? (1u + rng_range(rng, 8u)) : (1u + rng_range(rng, 4u))));
        cont = CONT_OC;
        zone = is_vk ? 30u : 32u;
    }} else {{
        static const uint8_t kRegMask[7] = {{
            CONT_ALL, CONT_EU, CONT_NA, CONT_SA, CONT_AF, CONT_AS, CONT_OC
        }};
        uint8_t want = (region < 7u) ? kRegMask[region] : CONT_ALL;
        if (!prefix_only && max_len == 3u)
            want = CONT_ALL; /* 3-char calls need 1-letter prefixes */
        const uint8_t max_pfx = (!prefix_only && max_len == 3u) ? 1u : 3u;

        uint32_t total_w = 0u;
        cw_prefix_t e;
        for (uint16_t i = 0u; i < CW_PREFIX_COUNT; i++) {{
            FW_ASSETS_Read(&kPrefixes[i], &e, sizeof(e));
            const uint8_t plen = (uint8_t)strlen(e.pfx);
            if ((e.cont & want) && plen <= max_pfx)
                total_w += e.weight;
        }}
        if (total_w == 0u) {{
            want = CONT_ALL;
            total_w = 1u;
        }}
        uint32_t pick = rng_range(rng, total_w);
        uint32_t acc  = 0u;
        cw_prefix_t sel = {{ "DL", CONT_EU, 14u, 200u }};
        for (uint16_t i = 0u; i < CW_PREFIX_COUNT; i++) {{
            FW_ASSETS_Read(&kPrefixes[i], &e, sizeof(e));
            const uint8_t plen = (uint8_t)strlen(e.pfx);
            if ((e.cont & want) && plen <= max_pfx) {{
                acc += e.weight;
                if (pick < acc) {{
                    sel = e;
                    break;
                }}
            }}
        }}
        for (uint8_t i = 0u; sel.pfx[i] != '\\0' && pos + 2u < cap; i++)
            dst[pos++] = sel.pfx[i];
        /* Append call area digit if prefix doesn't already end with digit */
        if (pos == 0u || !(dst[pos - 1u] >= '0' && dst[pos - 1u] <= '9')) {{
            dst[pos++] = (char)('0' + rng_range(rng, 10u));
        }}
        cont = sel.cont;
        zone = sel.zone;
    }}

    if (out_cont) *out_cont = cont;
    if (out_zone) *out_zone = zone;

    if (prefix_only) {{
        dst[pos] = '\\0';
        return pos;
    }}

    uint8_t suff_len;
    if (max_len == 0u) {{
        /* Unlimited: mostly 2-3 letters, occasional 1-letter */
        suff_len = (uint8_t)(1u + rng_range(rng, 3u));
        if (suff_len == 1u && rng_range(rng, 3u) != 0u)
            suff_len = (uint8_t)(2u + rng_range(rng, 2u));
    }} else {{
        int rem = (int)max_len - (int)pos;
        if (rem < 1) rem = 1;
        if (rem > 3) rem = 3;
        suff_len = (uint8_t)rem;
    }}
    for (uint8_t i = 0u; i < suff_len && pos + 1u < cap; i++)
        dst[pos++] = (char)('A' + rng_range(rng, 26u));

    /* Occasional /P or /M in unlimited mode (1 in 8 chance) */
    if (max_len == 0u && rng_range(rng, 8u) == 0u && pos + 3u < cap) {{
        dst[pos++] = '/';
        dst[pos++] = (rng_range(rng, 2u) == 0u) ? 'P' : 'M';
    }}
    dst[pos] = '\\0';
    return pos;
}}

/* ---- QSO Bot Content Pickers ---- */
static uint8_t pick_qso_cont(const cw_qso_item_t *arr, uint8_t count,
                             uint8_t want_cont, uint32_t *rng, char *dst, uint8_t cap)
{{
    uint8_t matches = 0u;
    uint8_t chosen  = 0u;
    cw_qso_item_t item;
    for (uint8_t i = 0u; i < count; i++) {{
        FW_ASSETS_Read(&arr[i], &item, sizeof(item));
        if (item.cont & want_cont) {{
            matches++;
            if (rng_range(rng, matches) == 0u)
                chosen = i;
        }}
    }}
    if (matches == 0u)
        chosen = (uint8_t)rng_range(rng, count);
    FW_ASSETS_Read(&arr[chosen], &item, sizeof(item));
    uint8_t n = 0u;
    while (item.text[n] != '\\0' && n + 1u < cap) {{
        dst[n] = item.text[n];
        n++;
    }}
    dst[n] = '\\0';
    return n;
}}

static uint8_t pick_fixed(const char (*arr)[10], uint8_t count, uint32_t *rng, char *dst, uint8_t cap)
{{
    char tmp[10];
    FW_ASSETS_Read(arr[rng_range(rng, count)], tmp, sizeof(tmp));
    uint8_t n = 0u;
    while (tmp[n] != '\\0' && n + 1u < cap) {{
        dst[n] = tmp[n];
        n++;
    }}
    dst[n] = '\\0';
    return n;
}}

uint8_t CW_CorporaPickName(uint8_t cont, uint32_t *rng, char *dst, uint8_t cap)
{{ return pick_qso_cont(kQsoNames, CW_QSO_NAME_COUNT, cont, rng, dst, cap); }}

uint8_t CW_CorporaPickQth(uint8_t cont, uint32_t *rng, char *dst, uint8_t cap)
{{ return pick_qso_cont(kQsoQths, CW_QSO_QTH_COUNT, cont, rng, dst, cap); }}

uint8_t CW_CorporaPickRig(uint32_t *rng, char *dst, uint8_t cap)
{{ return pick_fixed(kQsoRigs, CW_QSO_RIG_COUNT, rng, dst, cap); }}

uint8_t CW_CorporaPickAnt(uint32_t *rng, char *dst, uint8_t cap)
{{ return pick_fixed(kQsoAnts, CW_QSO_ANT_COUNT, rng, dst, cap); }}

uint8_t CW_CorporaPickWx(uint32_t *rng, char *dst, uint8_t cap)
{{ return pick_fixed(kQsoWxs, CW_QSO_WX_COUNT, rng, dst, cap); }}

uint8_t CW_CorporaPickSota(uint8_t cont, uint32_t *rng, char *dst, uint8_t cap)
{{ return pick_qso_cont(kQsoSota, CW_QSO_SOTA_COUNT, cont, rng, dst, cap); }}

uint8_t CW_CorporaPickPota(uint8_t cont, uint32_t *rng, char *dst, uint8_t cap)
{{ return pick_qso_cont(kQsoPota, CW_QSO_POTA_COUNT, cont, rng, dst, cap); }}

uint16_t CW_CorporaGetDefaultFileText(char *dst, uint16_t cap)
{{
    uint16_t len = (uint16_t)(sizeof(kDefaultFileText) - 1u);
    if (len >= cap) len = (uint16_t)(cap - 1u);
    FW_ASSETS_Read(kDefaultFileText, dst, len);
    dst[len] = '\\0';
    return len;
}}
"""

    with open(os.path.join(OUT_DIR, "cw_corpora.h"), "w", encoding="utf-8") as f:
        f.write(h_content)
    with open(os.path.join(OUT_DIR, "cw_corpora.c"), "w", encoding="utf-8") as f:
        f.write(c_content)

    total_fw_assets = (
        4 * 52 + len(abbr_blob) + 2 * len(abbr_offs) +
        len(word_blob) + 2 * len(word_offs) +
        len(prefixes) * 7 +
        (len(qso_names) + len(qso_qths) + len(qso_sota) + len(qso_pota)) * 12 +
        (len(qso_rigs) + len(qso_ants) + len(qso_wxs)) * 10 +
        len(default_file_text)
    )
    print(f"Generated cw_corpora.h/.c: {len(abbrevs)} abbrevs, {len(words)} words, {len(prefixes)} prefixes")
    print(f"Estimated FW_ASSETS size for corpora: {total_fw_assets} bytes")


if __name__ == "__main__":
    main()
