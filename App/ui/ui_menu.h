#ifndef UI_MENU_H
#define UI_MENU_H

#include <stdbool.h>
#include <stdint.h>
#include "driver/keyboard.h"

typedef enum {
    MVIEW_CATS = 0,       /* Level 0: 6 Top Categories */
    MVIEW_TRAINER_HUB,    /* Submenu: Morse Trainer Launchers + Options + Snapshots */
    MVIEW_TRAINER_OPTS,   /* Submenu: All Morserino-32 + Alt2 Trainer Parameters */
    MVIEW_KEYER_AUDIO,    /* Submenu: Keyer & Audio Parameters */
    MVIEW_RADIO_SYS,      /* Submenu: CW Radio & System Parameters */
    MVIEW_SNAPSHOTS,      /* Morserino-32 Snapshots Manager (1..4) */
    MVIEW_TEXT_EDIT,      /* On-radio Callsign / CW Memory text editor */
    MVIEW_ABOUT           /* Version / Multiboot Slot / Controls info */
} menu_view_t;

typedef enum {
    MACT_NONE = 0,
    MACT_RETURN_TRX,
    MACT_OPEN_STATS,
    MACT_LAUNCH_TRAINER,  /* arg = mt_mode_t */
    MACT_LAUNCH_QSOBOT,
    MACT_OPEN_CHANNELS,
    MACT_OPEN_MEMORIES,
    MACT_OPEN_TUNER,
    MACT_RETURN_MEMORIES,
    MACT_RF_RECONFIG,     /* radio setting changed -> reapply RX registers */
    MACT_LCD_RECONFIG,    /* contrast/invert/backlight changed */
    MACT_SPOT_TONE,       /* play brief reference spot tone */
    MACT_TOGGLE_FLASHLIGHT
} menu_action_t;

typedef struct {
    menu_view_t view;
    menu_view_t parent_view;
    uint8_t     cursor;
    uint8_t     saved_cat_cursor;
    uint8_t     saved_hub_cursor;
    bool        editing;
    int32_t     edit_val;
    int32_t     edit_min;
    int32_t     edit_max;
    int32_t     edit_step;
    uint8_t     confirm_cnt;       /* for double-confirm Reset actions */
    uint8_t     edit_mem_slot;     /* 0..7 when editing memory, 0xFF for my_call */
    char        text_buf[48];
    uint8_t     text_cap;
    uint8_t     text_pos;
    char        status_flash[24];
    uint8_t     flash_ticks;
} menu_state_t;

extern menu_state_t gMenuState;

void          UI_MenuOpen(void);
void          UI_MenuOpenView(menu_view_t view);
void          UI_MenuStartTextEdit(uint8_t mem_slot, menu_view_t return_view);
void          UI_MenuRender(void);
menu_action_t UI_MenuHandleKey(KEY_Code_t key, bool long_press, uint8_t *arg_out);

#endif
