#include "ui/ui.h"
#include "ui/helper.h"
#include "ui/ui_trx.h"
#include "ui/ui_menu.h"
#include "ui/ui_trainer.h"

#include <string.h>

#include "cw/cw_storage.h"
#include "driver/st7565.h"
#include "external/printf/printf.h"
#include "misc.h"
#include "version.h"

GUI_DisplayType_t gScreenToDisplay = DISPLAY_MAIN;

static char     s_toast_l1[20];
static char     s_toast_l2[20];
static uint32_t s_toast_until_ms = 0u;

void GUI_SelectNextDisplay(GUI_DisplayType_t Display)
{
    gScreenToDisplay = Display;
    gUpdateDisplay   = true;
    gUpdateStatus    = true;
}

void UI_DisplayWelcome(void)
{
    UI_StatusClear();
    UI_DisplayClear();
    UI_DrawStatusBar("K1-CW", "BOOT", false);

    UI_DrawBox(4u, 3u, 120u, 38u);
    UI_PrintBig2x("K1-CW", 32u, 7u);
    UI_PrintStringSmallBold("CW & MORSE SUITE", 4u, 124u, 3u);

    char sub[22];
    sprintf(sub, "%s  %s", Version, gCwCfg.my_call);
    GUI_DisplaySmallest(sub, 12u, 34u, false, true);

    UI_DrawFooter("HOLD MENU AT BOOT:MB", BuildCommit);
    ST7565_BlitStatusLine();
    ST7565_BlitFullScreen();
}

void UI_DisplayReleaseKeys(void)
{
    UI_StatusClear();
    UI_DisplayClear();
    UI_DrawStatusBar("K1-CW", "BOOT", false);
    UI_PrintStringSmallBold("RELEASE KEYS", 0u, 128u, 3u);
    ST7565_BlitStatusLine();
    ST7565_BlitFullScreen();
}

void UI_ShowToast(const char *line1, const char *line2, uint16_t ms)
{
    strncpy(s_toast_l1, line1 ? line1 : "", sizeof(s_toast_l1) - 1u);
    s_toast_l1[sizeof(s_toast_l1) - 1u] = '\0';
    strncpy(s_toast_l2, line2 ? line2 : "", sizeof(s_toast_l2) - 1u);
    s_toast_l2[sizeof(s_toast_l2) - 1u] = '\0';
    s_toast_until_ms = ms; /* caller/main updates expiry */
    gUpdateDisplay   = true;
}

void UI_RenderToBuffer(void)
{
    gUpdateDisplay = false;
    gUpdateStatus  = false;

    switch (gScreenToDisplay) {
        case DISPLAY_MAIN:
            UI_TrxRender();
            break;
        case DISPLAY_MENU:
            UI_MenuRender();
            break;
        case DISPLAY_TRAINER:
            UI_TrainerRender();
            break;
        case DISPLAY_QSOBOT:
            UI_QsoBotRender();
            break;
        case DISPLAY_STATS:
            UI_StatsRender();
            break;
        case DISPLAY_HUB:
            UI_TrxRenderHub();
            break;
        case DISPLAY_MEMORIES:
            UI_TrxRenderMemories();
            break;
        case DISPLAY_CHANNELS:
            UI_TrxRenderChannels();
            break;
        case DISPLAY_TUNER:
            UI_TrxRenderTuner();
            break;
        default:
            UI_TrxRender();
            break;
    }

    if (s_toast_until_ms > 0u) {
        UI_FillRect(10u, 14u, 108u, 26u, false);
        UI_DrawBox(10u, 14u, 108u, 26u);
        UI_PrintStringSmallBold(s_toast_l1, 12u, 116u, 2u);
        if (s_toast_l2[0])
            GUI_DisplaySmallest(s_toast_l2, 16u, 33u, false, true);
        s_toast_until_ms = 0u;
    }
}

bool UI_BlitNextLine(uint8_t *mask)
{
    if (!mask || *mask == 0u)
        return false;
    for (uint8_t bit = 0u; bit < 8u; bit++) {
        const uint8_t m = (uint8_t)(1u << bit);
        if ((*mask & m) != 0u) {
            *mask &= (uint8_t)~m;
            if (bit == 0u)
                ST7565_BlitStatusLine();
            else
                ST7565_BlitLine(bit - 1u);
            return true;
        }
    }
    return false;
}

void UI_RenderActive(void)
{
    UI_RenderToBuffer();
    ST7565_BlitStatusLine();
    ST7565_BlitFullScreen();
}
