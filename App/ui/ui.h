#ifndef UI_UI_H
#define UI_UI_H

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    DISPLAY_MAIN = 0,       /* CW Transceiver Home */
    DISPLAY_MENU,           /* 2-level Hierarchical Menu + Editors */
    DISPLAY_TRAINER,        /* Active Morse Trainer session */
    DISPLAY_QSOBOT,         /* Active QSO Bot session */
    DISPLAY_STATS,          /* Progress & Per-Char Mastery Dashboard */
    DISPLAY_HUB,            /* Quick Mode Hub (F+1) */
    DISPLAY_MEMORIES,       /* CW Memories Quick Popup (F+2) */
    DISPLAY_CHANNELS,       /* CW Band/Channel Picker (F+3) */
    DISPLAY_TUNER,          /* Live CW Audio Pan-Tuner & Band-Scan (F+MENU) */
    DISPLAY_COUNT
} GUI_DisplayType_t;

extern GUI_DisplayType_t gScreenToDisplay;

void GUI_SelectNextDisplay(GUI_DisplayType_t Display);
void UI_DisplayWelcome(void);
void UI_DisplayReleaseKeys(void);
void UI_ShowToast(const char *line1, const char *line2, uint16_t ms);
void UI_RenderToBuffer(void);
bool UI_BlitNextLine(uint8_t *mask);
void UI_RenderActive(void);

#endif
