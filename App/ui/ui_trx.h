#ifndef UI_TRX_H
#define UI_TRX_H

#include <stdbool.h>
#include <stdint.h>
#include "cw/cw_decoder.h"

/* Transceiver UI runtime state (driven by main loop) */
typedef struct {
    cw_dec_t dec;
    bool     in_tx;
    bool     rx_open;
    bool     spot_active;
    uint8_t  vfo_alert;       /* 0=OK, 1=TOT, 2=TXL, 3=BAT */
    char     input_digits[9];
    uint8_t  input_len;
    uint8_t  hub_cursor;
    uint8_t  mem_cursor;
    uint8_t  chan_cursor;
    uint8_t  active_mem_idx;  /* 0xFF = none */
} trx_ui_state_t;

extern trx_ui_state_t gTrxState;

void UI_TrxRender(void);
void UI_TrxBlitRxPartial(void);
void UI_TrxBlitTxPartial(void);
void UI_TrxRenderHub(void);
void UI_TrxRenderMemories(void);
void UI_TrxRenderChannels(void);

#endif
