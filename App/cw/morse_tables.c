#include "cw/morse_tables.h"

#include <string.h>

#ifdef ENABLE_FEAT_F4HWN_FW_ASSETS
#include "fw_assets.h"
#else
#define FW_ASSET
static inline void FW_ASSETS_Read(const void *src, void *dst, uint32_t len)
{
    memcpy(dst, src, len);
}
#endif

/* Parallel 51-entry tables in FW_ASSETS (0 bytes internal Flash). */
static const uint8_t kSymTable[MORSE_SYMBOLS] FW_ASSET = {
    'A','B','C','D','E','F','G','H','I','J','K','L','M',
    'N','O','P','Q','R','S','T','U','V','W','X','Y','Z',
    '0','1','2','3','4','5','6','7','8','9',
    '.',',',':','-','/','=','?','@','+',
    MORSE_AS, MORSE_KA, MORSE_KN, MORSE_SK, MORSE_VE, MORSE_BK
};

/* MSB-sentinel encoding: leading 1 bit followed by 0=dit, 1=dah.
 * Example: 'A' (.-) = 0b101 = 0x05; '<BK>' (-...-.-) = 0b11000101 = 0xC5. */
static const uint8_t kCodeTable[MORSE_SYMBOLS] FW_ASSET = {
    /* A-M */ 0x05,0x18,0x1A,0x0C,0x02,0x12,0x0E,0x10,0x04,0x17,0x0D,0x14,0x07,
    /* N-Z */ 0x06,0x0F,0x16,0x1D,0x0A,0x08,0x03,0x09,0x11,0x0B,0x19,0x1B,0x1C,
    /* 0-9 */ 0x3F,0x2F,0x27,0x23,0x21,0x20,0x30,0x38,0x3C,0x3E,
    /* .,: */ 0x55,0x73,0x78,
    /* -/= */ 0x61,0x32,0x31,
    /* ?@+ */ 0x4C,0x5A,0x2A,
    /* Pro */ 0x28,0x35,0x36,0x45,0x22,0xC5
    /* AS=.-...(0b101000=0x28), KA=-.-.-(0b110101=0x35), KN=-.--.(0b110110=0x36),
     * SK=...-. -(0b1000101=0x45), VE=...-.(0b100010=0x22), BK=-...-.-(0b11000101=0xC5) */
};

static uint8_t read_sym(uint8_t idx)
{
    uint8_t s = 0u;
    if (idx < MORSE_SYMBOLS)
        FW_ASSETS_Read(&kSymTable[idx], &s, 1u);
    return s;
}

static uint8_t read_code(uint8_t idx)
{
    uint8_t c = 0u;
    if (idx < MORSE_SYMBOLS)
        FW_ASSETS_Read(&kCodeTable[idx], &c, 1u);
    return c;
}

int8_t MORSE_Index(uint8_t sym)
{
    if (sym >= 'a' && sym <= 'z')
        sym = (uint8_t)(sym - 'a' + 'A');
    if (sym >= 'A' && sym <= 'Z')
        return (int8_t)(sym - 'A');
    if (sym >= '0' && sym <= '9')
        return (int8_t)(26u + (sym - '0'));
    if (sym >= MORSE_AS && sym <= MORSE_BK)
        return (int8_t)(45u + (sym - MORSE_AS));
    switch (sym) {
        case '.': return 36;
        case ',': return 37;
        case ':': return 38;
        case '-': return 39;
        case '/': return 40;
        case '=': return 41;
        case '?': return 42;
        case '@': return 43;
        case '+': return 44;
        default:  return -1;
    }
}

uint8_t MORSE_SymAt(uint8_t idx)
{
    return read_sym(idx);
}

uint8_t MORSE_Encode(uint8_t sym)
{
    const int8_t idx = MORSE_Index(sym);
    if (idx < 0)
        return 0u;
    return read_code((uint8_t)idx);
}

uint8_t MORSE_Decode(uint8_t code)
{
    if (code < 2u)
        return 0u;
    uint8_t codes[MORSE_SYMBOLS];
    FW_ASSETS_Read(kCodeTable, codes, sizeof(codes));
    for (uint8_t i = 0u; i < MORSE_SYMBOLS; i++) {
        if (codes[i] == code)
            return read_sym(i);
    }
    return 0u;
}

uint8_t MORSE_CodeLen(uint8_t code)
{
    if (code < 2u)
        return 0u;
    uint8_t len = 0u;
    while (code > 1u) {
        code >>= 1;
        len++;
    }
    return len;
}

uint8_t MORSE_Label(uint8_t sym, char *dst, uint8_t cap)
{
    if (!dst || cap < 2u)
        return 0u;
    const char *pro = NULL;
    switch (sym) {
        case MORSE_AS: pro = "<AS>"; break;
        case MORSE_KA: pro = "<KA>"; break;
        case MORSE_KN: pro = "<KN>"; break;
        case MORSE_SK: pro = "<SK>"; break;
        case MORSE_VE: pro = "<VE>"; break;
        case MORSE_BK: pro = "<BK>"; break;
        case '+':      pro = "<AR>"; break;
        case '=':      pro = "<BT>"; break;
        default: break;
    }
    if (pro) {
        uint8_t n = 0u;
        while (pro[n] && n + 1u < cap) {
            dst[n] = pro[n];
            n++;
        }
        dst[n] = '\0';
        return n;
    }
    if (sym >= 'a' && sym <= 'z')
        sym = (uint8_t)(sym - 'a' + 'A');
    dst[0] = (sym >= 0x20u && sym <= 0x7Eu) ? (char)sym : '?';
    dst[1] = '\0';
    return 1u;
}

char MORSE_ShortChar(uint8_t sym)
{
    if (sym >= 'a' && sym <= 'z')
        sym = (uint8_t)(sym - 'a' + 'A');
    if (sym >= 0x20u && sym <= 0x7Eu)
        return (char)sym;
    switch (sym) {
        case MORSE_AS: return '&';
        case MORSE_KA: return '^';
        case MORSE_KN: return '(';
        case MORSE_SK: return '$';
        case MORSE_VE: return '!';
        case MORSE_BK: return '#';
        default:       return '?';
    }
}

uint8_t MORSE_Pattern(uint8_t sym, char *dst, uint8_t cap)
{
    if (!dst || cap == 0u)
        return 0u;
    const uint8_t code = MORSE_Encode(sym);
    const uint8_t len  = MORSE_CodeLen(code);
    if (len == 0u) {
        dst[0] = '\0';
        return 0u;
    }
    uint8_t out = 0u;
    for (int8_t b = (int8_t)(len - 1u); b >= 0 && out + 1u < cap; b--) {
        dst[out++] = ((code >> b) & 1u) ? '-' : '.';
    }
    dst[out] = '\0';
    return out;
}

uint8_t MORSE_FromCourseChar(char c)
{
    switch (c) {
        case 'K': return MORSE_SK;
        case 'S': return MORSE_AS;
        case 'N': return MORSE_KN;
        case 'A': return MORSE_KA;
        case 'E': return MORSE_VE;
        case 'B': return MORSE_BK;
        default:
            if (c >= 'a' && c <= 'z')
                return (uint8_t)(c - 'a' + 'A');
            return (MORSE_Index((uint8_t)c) >= 0) ? (uint8_t)c : 0u;
    }
}

static uint8_t to_upper(char c)
{
    return (c >= 'a' && c <= 'z') ? (uint8_t)(c - 'a' + 'A') : (uint8_t)c;
}

uint8_t MORSE_ParseText(const char *text, const char *my_call, uint8_t *out, uint8_t max_out)
{
    if (!text || !out || max_out == 0u)
        return 0u;
    uint8_t n = 0u;
    for (uint16_t i = 0u; text[i] != '\0' && n < max_out; i++) {
        const char c = text[i];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            if (n > 0u && out[n - 1u] != ' ')
                out[n++] = ' ';
            continue;
        }
        /* {CALL} macro expansion */
        if (c == '{' && my_call &&
            to_upper(text[i + 1u]) == 'C' && to_upper(text[i + 2u]) == 'A' &&
            to_upper(text[i + 3u]) == 'L' && to_upper(text[i + 4u]) == 'L' &&
            text[i + 5u] == '}')
        {
            for (uint8_t k = 0u; my_call[k] != '\0' && n < max_out; k++) {
                const uint8_t u = to_upper(my_call[k]);
                if (MORSE_Index(u) >= 0)
                    out[n++] = u;
            }
            i += 5u;
            continue;
        }
        /* <XY> or [XY] prosign / control tag */
        if (c == '<' || c == '[') {
            const char close = (c == '<') ? '>' : ']';
            const uint8_t a = to_upper(text[i + 1u]);
            if (a != '\0' && text[i + 2u] == close) {
                if (a == 'P') { out[n++] = MORSE_PAUSE; i += 2u; continue; }
                if (a == 'T') { out[n++] = MORSE_TONE_TOGGLE; i += 2u; continue; }
            }
            const uint8_t b = a ? to_upper(text[i + 2u]) : 0u;
            if (b != '\0' && text[i + 3u] == close) {
                uint8_t tok = 0u;
                if (a == 'A' && b == 'R') tok = '+';
                else if (a == 'B' && b == 'T') tok = '=';
                else if (a == 'A' && b == 'S') tok = MORSE_AS;
                else if (a == 'K' && b == 'A') tok = MORSE_KA;
                else if (a == 'K' && b == 'N') tok = MORSE_KN;
                else if (a == 'S' && b == 'K') tok = MORSE_SK;
                else if (a == 'V' && b == 'E') tok = MORSE_VE;
                else if (a == 'B' && b == 'K') tok = MORSE_BK;
                if (tok != 0u) {
                    out[n++] = tok;
                    i += 3u;
                    continue;
                }
            }
        }
        /* \p / \t shorthand (Morserino-32 compatibility) */
        if (c == '\\' && text[i + 1u] != '\0') {
            const uint8_t a = to_upper(text[i + 1u]);
            if (a == 'P') { out[n++] = MORSE_PAUSE; i++; continue; }
            if (a == 'T') { out[n++] = MORSE_TONE_TOGGLE; i++; continue; }
        }
        const uint8_t u = to_upper(c);
        if (MORSE_Index(u) >= 0)
            out[n++] = u;
    }
    while (n > 0u && out[n - 1u] == ' ')
        n--;
    return n;
}
