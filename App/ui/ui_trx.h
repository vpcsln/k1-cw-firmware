#ifndef UI_TRX_H
#define UI_TRX_H

#include <stdbool.h>
#include <stdint.h>
#include "cw/cw_decoder.h"

#define UI_HUB_ITEMS 9u

/* Transceiver UI runtime state (driven by main loop) */
typedef struct {
    cw_dec_t dec;
    bool     in_tx;
    bool     rx_open;
    bool     spot_active;
    bool     scan_active;
    bool     flashlight_on;
    uint8_t  vfo_alert;       /* 0=OK, 1=TOT, 2=TXL, 3=BAT */
    char     input_digits[9];
    uint8_t  input_len;
    uint8_t  hub_cursor;
    uint8_t  mem_cursor;
    uint8_t  chan_cursor;
    uint8_t  active_mem_idx;  /* 0xFF = none */
    uint8_t  scan_cursor;     /* 0..63 cursor inside +/-16 kHz band scan */
    uint32_t zbt_flash_until_ms; /* brief LOCK badge flash after Auto-Zero-Beat */
    uint32_t scan_start_10hz; /* start frequency of band-scan snapshot */
    uint16_t scan_rssi[64];   /* 64-bin x 500 Hz RF RSSI band-scan snapshot */
} trx_ui_state_t;

extern trx_ui_state_t gTrxState;

void UI_TrxRender(void);
void UI_TrxBlitHeaderOnly(void);
void UI_TrxBlitHeaderAndMeter(void);
void UI_TrxBlitRxPartial(void);
void UI_TrxBlitTxPrepare(void);
void UI_TrxBlitTxLine(uint8_t line);
void UI_TrxBlitTxPartial(void);
void UI_TrxRenderTuner(void);
void UI_TrxBlitTunerLive(void);
void UI_TrxRenderHub(void);
void UI_TrxRenderMemories(void);
void UI_TrxRenderChannels(void);

#endif
