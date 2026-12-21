#ifndef CW_DECODER_H
#define CW_DECODER_H

#include <stdbool.h>
#include <stdint.h>

#define CW_DEC_LINE_CHARS  16u
#define CW_DEC_BUF_CHARS   32u
#define CW_DEC_MAX_DEPTH   7u

typedef void (*cw_dec_serial_cb_t)(bool is_tx, char ch);

typedef struct {
    /* RX RSSI & Audio-Goertzel envelope tracking */
    bool     rx_inited;
    bool     rx_audio_mode;      /* true when driven by live PA4 Goertzel DSP */
    bool     rx_down;
    bool     rx_cand;
    uint16_t rx_samples[3];
    uint8_t  rx_sample_idx;
    uint16_t rx_rssi_hdb;
    int32_t  rx_noise_q8;        /* idle RSSI floor (Q8 hdb) */
    int32_t  rx_dev_q8;          /* idle RSSI mean-abs deviation (Q8 hdb) */
    int32_t  rx_peak_q8;         /* active signal peak (Q8 hdb) */
    int32_t  rx_tone_peak_q8;    /* active audio Goertzel peak SNR (Q8 hdb) */
    uint16_t rx_thr_hdb;
    uint16_t rx_mark_max_excess; /* max (sig - thr) observed during current mark */
    uint8_t  rx_margin_idx;
    uint32_t rx_edge_ms;
    uint32_t rx_cand_ms;
    uint32_t rx_last_act_ms;
    uint16_t rx_dit_ms;
    uint8_t  rx_marks_seen;
    uint8_t  rx_code;
    uint8_t  rx_depth;
    uint8_t  rx_gap_stage;
    char     rx_pat[CW_DEC_MAX_DEPTH + 2u];
    char     rx_text[CW_DEC_BUF_CHARS + 1u];
    uint8_t  rx_len;
    bool     rx_dirty;

    /* TX element / straight-key decoder */
    uint16_t tx_dit_ms;
    uint32_t tx_last_up_ms;
    uint8_t  tx_code;
    uint8_t  tx_depth;
    uint8_t  tx_dahs;
    uint8_t  tx_gap_stage;
    char     tx_pat[CW_DEC_MAX_DEPTH + 2u];
    char     tx_text[CW_DEC_BUF_CHARS + 1u];
    uint8_t  tx_len;
    bool     tx_dirty;

    cw_dec_serial_cb_t serial_cb;
} cw_dec_t;

void    CW_DecInit(cw_dec_t *d, uint8_t tx_wpm);
void    CW_DecSetSerialCb(cw_dec_t *d, cw_dec_serial_cb_t cb);
void    CW_DecClear(cw_dec_t *d);
void    CW_DecResetRxBaseline(cw_dec_t *d);
void    CW_DecClearRxPartial(cw_dec_t *d);
uint8_t CW_DecCycleMargin(cw_dec_t *d);
uint8_t CW_DecGetMarginDb(const cw_dec_t *d);
uint8_t CW_DecGetRxWpm(const cw_dec_t *d);
bool    CW_DecRxRecentlyActive(const cw_dec_t *d, uint32_t now_ms, uint32_t window_ms);

/* Pure RSSI envelope feed (fallback & host tests). */
void    CW_DecFeedRxRssi(cw_dec_t *d, uint16_t raw_rssi_hdb, uint32_t now_ms);

/* Primary hybrid Audio-Goertzel + RSSI feed (noise/QRN-immune narrowband CW decode). */
void    CW_DecFeedRxTone(cw_dec_t *d, uint16_t raw_rssi_hdb,
                         uint16_t tone_snr_hdb, bool tone_valid, uint32_t now_ms);

void    CW_DecTxResetTiming(cw_dec_t *d, uint8_t wpm);
void    CW_DecTxElem(cw_dec_t *d, bool is_dah, uint32_t now_ms, uint16_t dit_ms);
void    CW_DecTxMark(cw_dec_t *d, uint32_t mark_ms, uint32_t now_ms, uint16_t nom_dit_ms);
void    CW_DecTxTick(cw_dec_t *d, uint32_t now_ms, bool key_down);
void    CW_DecTxFlush(cw_dec_t *d);
void    CW_DecTxSym(cw_dec_t *d, uint8_t sym);

#endif
