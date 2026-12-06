#include "ui/helper.h"

#include <string.h>

#include "bitmaps.h"
#include "cw/morse_tables.h"
#include "driver/st7565.h"
#include "external/printf/printf.h"
#include "font.h"
#include "fw_assets.h"
#include "helper/battery.h"
#include "misc.h"
#include "ui/battery.h"

void UI_LoadText(char *buffer, uint32_t size, UI_Text_t text)
{
    (void)text;
    if (!buffer || size == 0u) return;
    strncpy(buffer, "Press any key", size - 1u);
    buffer[size - 1u] = '\0';
}

void UI_DisplayClear(void)
{
    memset(gFrameBuffer, 0, sizeof(gFrameBuffer));
}

void UI_StatusClear(void)
{
    memset(gStatusLine, 0, sizeof(gStatusLine));
}

void UI_SetPixel(uint8_t x, uint8_t y, bool on)
{
    if (x >= LCD_WIDTH || y >= 56u)
        return;
    const uint8_t page = y >> 3;
    const uint8_t bit  = (uint8_t)(1u << (y & 7u));
    if (on) gFrameBuffer[page][x] |= bit;
    else    gFrameBuffer[page][x] &= (uint8_t)~bit;
}

void UI_InvertPixel(uint8_t x, uint8_t y)
{
    if (x >= LCD_WIDTH || y >= 56u)
        return;
    gFrameBuffer[y >> 3][x] ^= (uint8_t)(1u << (y & 7u));
}

static void put_status_pixel(uint8_t x, uint8_t y, bool on)
{
    if (x >= LCD_WIDTH || y >= 8u)
        return;
    const uint8_t bit = (uint8_t)(1u << y);
    if (on) gStatusLine[x] |= bit;
    else    gStatusLine[x] &= (uint8_t)~bit;
}

void UI_FillRect(uint8_t x, uint8_t y, uint8_t w, uint8_t h, bool on)
{
    for (uint8_t dy = 0u; dy < h; dy++) {
        for (uint8_t dx = 0u; dx < w; dx++)
            UI_SetPixel((uint8_t)(x + dx), (uint8_t)(y + dy), on);
    }
}

void UI_InvertRect(uint8_t x, uint8_t y, uint8_t w, uint8_t h)
{
    for (uint8_t dy = 0u; dy < h; dy++) {
        for (uint8_t dx = 0u; dx < w; dx++)
            UI_InvertPixel((uint8_t)(x + dx), (uint8_t)(y + dy));
    }
}

void UI_DrawHLine(uint8_t x, uint8_t y, uint8_t w, bool on)
{
    for (uint8_t dx = 0u; dx < w; dx++)
        UI_SetPixel((uint8_t)(x + dx), y, on);
}

void UI_DrawVLine(uint8_t x, uint8_t y, uint8_t h, bool on)
{
    for (uint8_t dy = 0u; dy < h; dy++)
        UI_SetPixel(x, (uint8_t)(y + dy), on);
}

void UI_DrawBox(uint8_t x, uint8_t y, uint8_t w, uint8_t h)
{
    if (w < 2u || h < 2u) return;
    UI_DrawHLine(x, y, w, true);
    UI_DrawHLine(x, (uint8_t)(y + h - 1u), w, true);
    UI_DrawVLine(x, y, h, true);
    UI_DrawVLine((uint8_t)(x + w - 1u), y, h, true);
}

static void read_small_glyph(const uint8_t *font, uint8_t ch, uint8_t out[FONT_SMALL_WIDTH])
{
    if (ch <= ' ' || ch > 0x7Eu) {
        memset(out, 0, FONT_SMALL_WIDTH);
        return;
    }
    const uint8_t idx = (uint8_t)(ch - 0x21u);
    FW_ASSETS_Read(font + (uint32_t)idx * FONT_SMALL_WIDTH, out, FONT_SMALL_WIDTH);
}

static void print_small(const char *pString, uint8_t Start, uint8_t End,
                        uint8_t Line, const uint8_t *font, bool invert)
{
    if (!pString || Line >= FRAME_LINES)
        return;
    const size_t len = strlen(pString);
    const uint8_t char_w = 7u;
    if (End > Start) {
        const uint8_t span = (uint8_t)(End - Start);
        const uint16_t tw  = (uint16_t)len * char_w;
        if (tw < span)
            Start = (uint8_t)(Start + (span - tw) / 2u);
    }

    uint8_t x = Start;
    for (size_t i = 0u; i < len && x + FONT_SMALL_WIDTH <= LCD_WIDTH; i++) {
        uint8_t glyph[FONT_SMALL_WIDTH];
        read_small_glyph(font, (uint8_t)pString[i], glyph);
        for (uint8_t c = 0u; c < FONT_SMALL_WIDTH; c++)
            gFrameBuffer[Line][x + c] = invert ? (uint8_t)~glyph[c] : glyph[c];
        if (x + FONT_SMALL_WIDTH < LCD_WIDTH)
            gFrameBuffer[Line][x + FONT_SMALL_WIDTH] = invert ? 0xFFu : 0x00u;
        x = (uint8_t)(x + char_w);
    }
}

void UI_PrintStringSmallNormal(const char *pString, uint8_t Start, uint8_t End, uint8_t Line)
{
    print_small(pString, Start, End, Line, FONT_SMALL_NORMAL, false);
}

void UI_PrintStringSmallBold(const char *pString, uint8_t Start, uint8_t End, uint8_t Line)
{
    print_small(pString, Start, End, Line, FONT_SMALL_BOLD, false);
}

void UI_PrintStringSmallNormalInverse(const char *pString, uint8_t Start, uint8_t End, uint8_t Line)
{
    print_small(pString, Start, End, Line, FONT_SMALL_NORMAL, true);
}

void UI_PrintStringSmallBufferNormal(const char *pString, uint8_t *buffer)
{
    if (!pString || !buffer) return;
    for (size_t i = 0u; pString[i] != '\0'; i++) {
        uint8_t glyph[FONT_SMALL_WIDTH];
        read_small_glyph(FONT_SMALL_NORMAL, (uint8_t)pString[i], glyph);
        memcpy(buffer + i * 7u, glyph, FONT_SMALL_WIDTH);
    }
}

void GUI_DisplaySmallest(const char *pString, uint8_t x, uint8_t y, bool statusbar, bool fill)
{
    if (!pString) return;
    for (size_t i = 0u; pString[i] != '\0'; i++) {
        uint8_t ch = (uint8_t)pString[i];
        if (ch < 32u || ch > 127u) ch = 32u;
        uint8_t cols[3];
        FW_ASSETS_Read(gFont3x5[ch - 32u], cols, 3u);
        for (uint8_t c = 0u; c < 3u; c++) {
            for (uint8_t r = 0u; r < 5u; r++) {
                if ((cols[c] >> r) & 1u) {
                    if (statusbar) put_status_pixel((uint8_t)(x + c), (uint8_t)(y + r), fill);
                    else           UI_SetPixel((uint8_t)(x + c), (uint8_t)(y + r), fill);
                }
            }
        }
        x = (uint8_t)(x + 4u);
        if (x >= LCD_WIDTH) break;
    }
}

void GUI_DisplaySmallestInverse(const char *pString, uint8_t x, uint8_t Line,
                                bool statusbar, bool fill, uint8_t endX)
{
    if (!pString) return;
    if (endX >= LCD_WIDTH) endX = LCD_WIDTH - 1u;
    const uint8_t start_x = (x > 0u) ? (uint8_t)(x - 1u) : 0u;

    if (statusbar) {
        for (uint8_t col = start_x; col <= endX; col++)
            gStatusLine[col] = (col == start_x || col == endX) ? 0x3Eu : 0x7Fu;
        GUI_DisplaySmallest(pString, x, 1u, true, !fill);
    } else if (Line < FRAME_LINES) {
        for (uint8_t col = start_x; col <= endX; col++)
            gFrameBuffer[Line][col] = (col == start_x || col == endX) ? 0x3Eu : 0x7Fu;
        GUI_DisplaySmallest(pString, x, (uint8_t)(Line * 8u + 1u), false, !fill);
    }
}

void UI_DrawMenuKeyHints(const char *act_menu, const char *act_exit)
{
    memset(gFrameBuffer[6], 0, LCD_WIDTH);
    UI_DrawHLine(0u, 48u, LCD_WIDTH, true);
    if (act_menu) {
        char buf[20];
        sprintf(buf, "M:%s", act_menu);
        GUI_DisplaySmallest(buf, 2u, 50u, false, true);
    }
    if (act_exit) {
        char buf[20];
        sprintf(buf, "E:%s", act_exit);
        const uint8_t w = (uint8_t)(strlen(buf) * 4u);
        const uint8_t x = (w < 126u) ? (uint8_t)(126u - w) : 64u;
        GUI_DisplaySmallest(buf, x, 50u, false, true);
    }
}

void UI_PrintSmallAt(const char *str, uint8_t x, uint8_t y, bool bold, bool on)
{
    if (!str) return;
    const uint8_t *font = bold ? FONT_SMALL_BOLD : FONT_SMALL_NORMAL;
    for (size_t i = 0u; str[i] != '\0' && x + FONT_SMALL_WIDTH <= LCD_WIDTH; i++) {
        uint8_t glyph[FONT_SMALL_WIDTH];
        read_small_glyph(font, (uint8_t)str[i], glyph);
        for (uint8_t c = 0u; c < FONT_SMALL_WIDTH; c++) {
            for (uint8_t r = 0u; r < 7u; r++) {
                if ((glyph[c] >> r) & 1u)
                    UI_SetPixel((uint8_t)(x + c), (uint8_t)(y + r), on);
            }
        }
        x = (uint8_t)(x + 7u);
    }
}

void UI_PrintBig2x(const char *str, uint8_t x, uint8_t y)
{
    if (!str) return;
    for (size_t i = 0u; str[i] != '\0' && x + 12u <= LCD_WIDTH; i++) {
        uint8_t glyph[FONT_SMALL_WIDTH];
        read_small_glyph(FONT_SMALL_BOLD, (uint8_t)str[i], glyph);
        for (uint8_t c = 0u; c < FONT_SMALL_WIDTH; c++) {
            for (uint8_t r = 0u; r < 7u; r++) {
                if ((glyph[c] >> r) & 1u) {
                    UI_SetPixel((uint8_t)(x + c * 2u),      (uint8_t)(y + r * 2u),      true);
                    UI_SetPixel((uint8_t)(x + c * 2u + 1u), (uint8_t)(y + r * 2u),      true);
                    UI_SetPixel((uint8_t)(x + c * 2u),      (uint8_t)(y + r * 2u + 1u), true);
                    UI_SetPixel((uint8_t)(x + c * 2u + 1u), (uint8_t)(y + r * 2u + 1u), true);
                }
            }
        }
        x = (uint8_t)(x + 13u);
    }
}

void UI_DrawMorseBlocks(uint8_t sym, uint8_t x, uint8_t y)
{
    const uint8_t code = MORSE_Encode(sym);
    const uint8_t len  = MORSE_CodeLen(code);
    if (len == 0u) return;

    /* Shrink blocks slightly for long 6-7 element prosigns so they always fit */
    const uint8_t dot_w  = (len <= 5u) ? 4u : 3u;
    const uint8_t dash_w = (len <= 5u) ? 11u : 8u;
    const uint8_t gap_w  = (len <= 5u) ? 3u : 2u;

    for (int8_t b = (int8_t)(len - 1u); b >= 0; b--) {
        const bool is_dah = ((code >> b) & 1u) != 0u;
        const uint8_t w   = is_dah ? dash_w : dot_w;
        if (x + w > LCD_WIDTH - 2u) break;
        UI_FillRect(x, y, w, 5u, true);
        x = (uint8_t)(x + w + gap_w);
    }
}

void UI_DrawProgressBar(uint8_t x, uint8_t y, uint8_t w, uint8_t h, uint8_t pct)
{
    if (w < 4u || h < 3u) return;
    if (pct > 100u) pct = 100u;
    UI_FillRect(x, y, w, h, false);
    UI_DrawBox(x, y, w, h);
    const uint8_t inner_w = (uint8_t)(w - 4u);
    const uint8_t fill_w  = (uint8_t)(((uint16_t)inner_w * pct + 50u) / 100u);
    if (fill_w > 0u)
        UI_FillRect((uint8_t)(x + 2u), (uint8_t)(y + 2u), fill_w, (uint8_t)(h - 4u), true);
}

void UI_DrawScrollbar(uint8_t top_y, uint8_t h, uint8_t pos, uint8_t vis, uint8_t total)
{
    if (total <= vis || h < 6u) return;
    /* Dotted track on x=126 */
    for (uint8_t y = top_y; y < top_y + h; y += 2u)
        UI_SetPixel(126u, y, true);
    uint8_t thumb_h = (uint8_t)(((uint16_t)h * vis) / total);
    if (thumb_h < 4u) thumb_h = 4u;
    uint8_t max_pos = (uint8_t)(total - vis);
    uint8_t thumb_y = (uint8_t)(top_y + ((uint16_t)(h - thumb_h) * pos) / max_pos);
    UI_FillRect(125u, thumb_y, 3u, thumb_h, true);
}

void UI_DrawStatusBar(const char *mode_tag, const char *rf_tag, bool show_f)
{
    UI_StatusClear();
    uint8_t x = 1u;
    if (mode_tag && mode_tag[0]) {
        const uint8_t len = (uint8_t)strlen(mode_tag);
        const uint8_t end = (uint8_t)(x + len * 4u);
        GUI_DisplaySmallestInverse(mode_tag, (uint8_t)(x + 1u), 0u, true, true, end);
        x = (uint8_t)(end + 3u);
    }
    if (rf_tag && rf_tag[0]) {
        GUI_DisplaySmallest(rf_tag, x, 1u, true, true);
        x = (uint8_t)(x + strlen(rf_tag) * 4u + 3u);
    }
    if (show_f) {
        GUI_DisplaySmallestInverse("F", (uint8_t)(x + 1u), 0u, true, true, (uint8_t)(x + 5u));
    }

    /* Right: battery percentage + icon */
    const uint8_t bx = (uint8_t)(LCD_WIDTH - sizeof(BITMAP_BatteryLevel1));
    UI_DrawBattery(gStatusLine + bx, gBatteryDisplayLevel, gLowBatteryBlink);
    char bstr[6];
    sprintf(bstr, "%u%%", (unsigned)BATTERY_VoltsToPercent(gBatteryVoltageAverage));
    const uint8_t bw = (uint8_t)(strlen(bstr) * 4u);
    if (bx > bw + 2u)
        GUI_DisplaySmallest(bstr, (uint8_t)(bx - bw - 1u), 1u, true, true);
}

void UI_DrawFooter(const char *left_hint, const char *right_hint)
{
    memset(gFrameBuffer[6], 0, LCD_WIDTH);
    UI_DrawHLine(0u, 48u, LCD_WIDTH, true);
    if (left_hint && left_hint[0])
        GUI_DisplaySmallest(left_hint, 1u, 50u, false, true);
    if (right_hint && right_hint[0]) {
        const uint8_t w = (uint8_t)(strlen(right_hint) * 4u);
        const uint8_t x = (w < 127u) ? (uint8_t)(127u - w) : 64u;
        GUI_DisplaySmallest(right_hint, x, 50u, false, true);
    }
}

void UI_DrawPill(const char *text, uint8_t x, uint8_t y, uint8_t min_w, bool active)
{
    const size_t len = strlen(text);
    const uint8_t tw = len ? (uint8_t)(len * 4u - 1u) : 0u;
    uint8_t w = (uint8_t)(tw + 6u);
    if (w < min_w) w = min_w;
    const uint8_t tx = (uint8_t)(x + (w - tw) / 2u);
    if (active) {
        UI_FillRect(x, y, w, 9u, true);
        GUI_DisplaySmallest(text, tx, (uint8_t)(y + 2u), false, false);
    } else {
        UI_FillRect(x, y, w, 9u, false);
        UI_DrawBox(x, y, w, 9u);
        GUI_DisplaySmallest(text, tx, (uint8_t)(y + 2u), false, true);
    }
}
