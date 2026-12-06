#ifndef UI_HELPER_H
#define UI_HELPER_H

#include <stdbool.h>
#include <stdint.h>

#define UI_TEXT_SIZE 17u

typedef enum {
    UI_TEXT_PRESS_ANY_KEY = 0,
    UI_TEXT_COUNT
} UI_Text_t;

/* Compatibility helpers required by protected App/ui/multiboot.c */
void UI_LoadText(char *buffer, uint32_t size, UI_Text_t text);
void UI_DisplayClear(void);
void UI_StatusClear(void);
void UI_PrintStringSmallNormal(const char *pString, uint8_t Start, uint8_t End, uint8_t Line);
void UI_PrintStringSmallBold(const char *pString, uint8_t Start, uint8_t End, uint8_t Line);
void UI_PrintStringSmallNormalInverse(const char *pString, uint8_t Start, uint8_t End, uint8_t Line);
void UI_PrintStringSmallBufferNormal(const char *pString, uint8_t *buffer);
void GUI_DisplaySmallest(const char *pString, uint8_t x, uint8_t y, bool statusbar, bool fill);
void GUI_DisplaySmallestInverse(const char *pString, uint8_t x, uint8_t Line, bool statusbar, bool fill, uint8_t endX);
void UI_DrawMenuKeyHints(const char *act_menu, const char *act_exit);

/* Clean K1-CW 128x64 ST7565 drawing primitives (y = 0..55 in gFrameBuffer) */
void UI_SetPixel(uint8_t x, uint8_t y, bool on);
void UI_InvertPixel(uint8_t x, uint8_t y);
void UI_FillRect(uint8_t x, uint8_t y, uint8_t w, uint8_t h, bool on);
void UI_InvertRect(uint8_t x, uint8_t y, uint8_t w, uint8_t h);
void UI_DrawBox(uint8_t x, uint8_t y, uint8_t w, uint8_t h);
void UI_DrawHLine(uint8_t x, uint8_t y, uint8_t w, bool on);
void UI_DrawVLine(uint8_t x, uint8_t y, uint8_t h, bool on);

/* High-level widgets */
void UI_PrintSmallAt(const char *str, uint8_t x, uint8_t y, bool bold, bool on);
void UI_PrintBig2x(const char *str, uint8_t x, uint8_t y);
void UI_DrawMorseBlocks(uint8_t sym, uint8_t x, uint8_t y);
void UI_DrawProgressBar(uint8_t x, uint8_t y, uint8_t w, uint8_t h, uint8_t pct);
void UI_DrawScrollbar(uint8_t top_y, uint8_t h, uint8_t pos, uint8_t vis, uint8_t total);
void UI_DrawStatusBar(const char *mode_tag, const char *rf_tag, bool show_f);
void UI_DrawFooter(const char *left_hint, const char *right_hint);
void UI_DrawPill(const char *text, uint8_t x, uint8_t y, uint8_t min_w, bool active);

#endif
