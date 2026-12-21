#include "usb/usb_proto.h"

#include <string.h>

#include "py32f0xx.h"

#include "cw/cw_rf.h"
#include "cw/cw_rx_dsp.h"
#include "cw/cw_storage.h"
#include "driver/crc.h"
#include "driver/mb_flash.h"
#include "driver/py25q16.h"
#include "driver/vcp.h"
#include "external/printf/printf.h"
#include "fw_assets.h"
#include "misc.h"
#include "trainer/morse_trainer.h"
#include "ui/multiboot.h"
#include "ui/ui_trx.h"
#include "version.h"

usb_cat_req_t gUsbCatReq;

/* Raw external-flash read (0x0738), same limits as the F4HWN dump protocol */
#define EXT_READ_CHUNK  128u
#define EXT_FLASH_SIZE  0x00200000u

/* ---- F4HWN / UV Studio / k1ctl binary protocol constants ---------------- */
static const uint8_t kObf[16] = {
    0x16, 0x6C, 0x14, 0xE6, 0x2E, 0x91, 0x0D, 0x40,
    0x21, 0x35, 0xD5, 0x40, 0x13, 0x03, 0xE9, 0x80
};

typedef struct __attribute__((packed)) {
    uint16_t id;
    uint16_t size;
} bin_hdr_t;

static uint32_t s_rx_read  = 0u;
static uint32_t s_session_ts = 0u;

/* Binary frame parser state */
static uint8_t  s_bin_state = 0u; /* 0=idle, 1=saw AB, 2=len_lo, 3=len_hi, 4=body, 5=foot0, 6=foot1 */
static uint16_t s_bin_len   = 0u;
static uint16_t s_bin_pos   = 0u;
static uint8_t  s_bin_buf[264];

/* ASCII CAT / K1-CW CLI line accumulator */
static char     s_line[128];
static uint8_t  s_line_len = 0u;

/* File upload accumulator (!FILEBEGIN / !F <chunk> / !FILEEND) */
static uint16_t s_file_rx_len = 0u; /* text collects in gCwFileBuf while gCwFileBusy */

void USB_ProtoInit(void)
{
    memset(&gUsbCatReq, 0, sizeof(gUsbCatReq));
    s_rx_read        = VCP_RxBufPointer;
    s_bin_state      = 0u;
    s_line_len       = 0u;
    gCwFileBusy      = false;
}

static void send_bin_reply(const void *payload, uint16_t len)
{
    if (len > 144u) len = 144u;
    uint8_t frame[160];
    frame[0] = 0xABu;
    frame[1] = 0xCDu;
    frame[2] = (uint8_t)(len & 0xFFu);
    frame[3] = (uint8_t)(len >> 8);
    memcpy(frame + 4u, payload, len);
    frame[4u + len]      = 0xFFu;
    frame[4u + len + 1u] = 0xFFu;
    for (uint16_t i = 0u; i < len + 2u; i++)
        frame[4u + i] ^= kObf[i & 15u];
    frame[6u + len] = 0xDCu;
    frame[7u + len] = 0xBAu;
    VCP_SendReply(frame, (uint32_t)(len + 8u));
}

static uint32_t rd_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint16_t rd_u16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static void handle_bin_command(const uint8_t *buf, uint16_t total_len)
{
    if (total_len < 4u) return;
    const uint16_t id   = rd_u16(buf);
    const uint16_t size = rd_u16(buf + 2u);
    const uint8_t *data = buf + 4u;

    switch (id) {
        case 0x0514u: {
            if (size >= 4u)
                s_session_ts = rd_u32(data);
            gSerialConfigCountDown_500ms = 12u;
            struct __attribute__((packed)) {
                bin_hdr_t hdr;
                char      ver[16];
                uint8_t   has_aes;
                uint8_t   locked;
                uint8_t   pad[2];
                uint32_t  chal[4];
            } rep;
            memset(&rep, 0, sizeof(rep));
            rep.hdr.id   = 0x0515u;
            rep.hdr.size = sizeof(rep) - sizeof(bin_hdr_t);
            strncpy(rep.ver, Version, sizeof(rep.ver) - 1u);
            send_bin_reply(&rep, sizeof(rep));
            break;
        }
        case 0x05DDu:
            NVIC_SystemReset();
            break;
        case 0x0720u: { /* slot info */
            if (size < 1u) break;
            const uint8_t slot = data[0];
            mb_slot_header_t hdr;
            memset(&hdr, 0, sizeof(hdr));
            const uint8_t st = MB_SlotInfo(slot, &hdr);
            struct __attribute__((packed)) {
                bin_hdr_t hdr;
                uint8_t   slot;
                uint8_t   status;
                uint8_t   body[sizeof(mb_slot_header_t)];
            } rep;
            rep.hdr.id   = 0x0721u;
            rep.hdr.size = 2u + sizeof(mb_slot_header_t);
            rep.slot     = slot;
            rep.status   = st;
            memcpy(rep.body, &hdr, sizeof(hdr));
            send_bin_reply(&rep, sizeof(rep));
            break;
        }
        case 0x0722u: { /* slot erase */
            if (size < 6u) break;
            gSerialConfigCountDown_500ms = 12u;
            const uint8_t  slot = data[0];
            const uint32_t ts   = rd_u32(data + 2u);
            const uint8_t  st   = (ts != s_session_ts) ? MB_ERR_AUTH : MB_SlotErase(slot);
            struct __attribute__((packed)) { bin_hdr_t hdr; uint8_t slot; uint8_t st; } rep = {
                { 0x0723u, 2u }, slot, st
            };
            send_bin_reply(&rep, sizeof(rep));
            break;
        }
        case 0x0724u: { /* slot write */
            if (size < 12u) break;
            gSerialConfigCountDown_500ms = 12u;
            const uint8_t  slot = data[0];
            const uint32_t off  = rd_u32(data + 2u);
            const uint16_t len  = rd_u16(data + 6u);
            const uint32_t ts   = rd_u32(data + 8u);
            uint8_t st;
            if (ts != s_session_ts)       st = MB_ERR_AUTH;
            else if (len > size - 12u)    st = MB_ERR_SIZE;
            else                          st = MB_SlotWrite(slot, off, data + 12u, len);
            struct __attribute__((packed)) { bin_hdr_t hdr; uint8_t slot; uint8_t st; } rep = {
                { 0x0725u, 2u }, slot, st
            };
            send_bin_reply(&rep, sizeof(rep));
            break;
        }
        case 0x0726u: { /* slot validate */
            if (size < 1u) break;
            gSerialConfigCountDown_500ms = 12u;
            const uint8_t slot = data[0];
            uint32_t crc = 0u;
            const uint8_t st = MB_ValidateSlot(slot, NULL, &crc);
            struct __attribute__((packed)) {
                bin_hdr_t hdr;
                uint32_t  crc;
                uint8_t   slot;
                uint8_t   st;
            } rep = { { 0x0727u, 6u }, crc, slot, st };
            send_bin_reply(&rep, sizeof(rep));
            break;
        }
        case 0x0728u: { /* config bank erase */
            if (size < 6u) break;
            gSerialConfigCountDown_500ms = 12u;
            const uint8_t  bank = data[0];
            const uint32_t ts   = rd_u32(data + 2u);
            const uint8_t  st   = (ts != s_session_ts) ? MB_ERR_AUTH : MB_BankErase(bank);
            struct __attribute__((packed)) { bin_hdr_t hdr; uint8_t bank; uint8_t st; } rep = {
                { 0x0729u, 2u }, bank, st
            };
            send_bin_reply(&rep, sizeof(rep));
            break;
        }
        case 0x0738u: { /* read raw external flash by physical address (read only) */
            if (size != 10u) break;
            gSerialConfigCountDown_500ms = 12u;
            const uint32_t addr = rd_u32(data);
            const uint16_t len  = rd_u16(data + 4u);
            struct __attribute__((packed)) {
                bin_hdr_t hdr;
                uint32_t  addr;
                uint16_t  size;
                uint8_t   st;
                uint8_t   body[EXT_READ_CHUNK];
            } rep;
            memset(&rep, 0, sizeof(rep));
            if (rd_u32(data + 6u) != s_session_ts)
                rep.st = MB_ERR_AUTH;
            else if (len == 0u || len > sizeof(rep.body) ||
                     addr > EXT_FLASH_SIZE || len > EXT_FLASH_SIZE - addr)
                rep.st = MB_ERR_SIZE;
            else {
                PY25Q16_ReadBufferPhysical(addr, rep.body, len);
                rep.st   = MB_OK;
                rep.size = len;
            }
            rep.hdr.id   = 0x0739u;
            rep.hdr.size = (uint16_t)(7u + rep.size);
            rep.addr     = addr;
            send_bin_reply(&rep, (uint16_t)(11u + rep.size));
            break;
        }
        case 0x0750u: { /* asset info */
            if (size < 1u) break;
            gSerialConfigCountDown_500ms = 12u;
            const uint8_t running = MB_GetRunningSlot();
            uint8_t slot = (data[0] == 0xFFu) ? running : data[0];
            fw_assets_header_t ah;
            memset(&ah, 0, sizeof(ah));
            const uint8_t st = MB_AssetValidate(slot, slot == running ? FW_ASSETS_BuildId() : NULL,
                                                FW_ASSETS_PayloadSize(), &ah);
            struct __attribute__((packed)) {
                bin_hdr_t hdr;
                uint8_t   slot;
                uint8_t   st;
                uint8_t   running;
                uint8_t   loaded;
                uint8_t   ahdr[sizeof(fw_assets_header_t)];
                uint8_t   bid[FW_ASSETS_BUILD_ID_LEN];
            } rep;
            rep.hdr.id   = 0x0751u;
            rep.hdr.size = 4u + sizeof(fw_assets_header_t) + FW_ASSETS_BUILD_ID_LEN;
            rep.slot     = slot;
            rep.st       = st;
            rep.running  = running;
            rep.loaded   = FW_ASSETS_IsValid() ? 1u : 0u;
            memcpy(rep.ahdr, &ah, sizeof(ah));
            memcpy(rep.bid, FW_ASSETS_BuildId(), FW_ASSETS_BUILD_ID_LEN);
            send_bin_reply(&rep, sizeof(rep));
            break;
        }
        case 0x0752u: { /* asset erase */
            if (size < 6u) break;
            gSerialConfigCountDown_500ms = 12u;
            uint8_t slot = (data[0] == 0xFFu) ? MB_GetRunningSlot() : data[0];
            const uint32_t ts = rd_u32(data + 2u);
            uint8_t st = MB_ERR_AUTH;
            if (ts == s_session_ts) {
                if (slot == MB_GetRunningSlot())
                    FW_ASSETS_Invalidate();
                st = MB_AssetErase(slot);
            }
            struct __attribute__((packed)) { bin_hdr_t hdr; uint8_t slot; uint8_t st; } rep = {
                { 0x0753u, 2u }, slot, st
            };
            send_bin_reply(&rep, sizeof(rep));
            break;
        }
        case 0x0754u: { /* asset write */
            if (size < 12u) break;
            gSerialConfigCountDown_500ms = 12u;
            uint8_t slot = (data[0] == 0xFFu) ? MB_GetRunningSlot() : data[0];
            const uint32_t off = rd_u32(data + 2u);
            const uint16_t len = rd_u16(data + 6u);
            const uint32_t ts  = rd_u32(data + 8u);
            uint8_t st;
            if (ts != s_session_ts)       st = MB_ERR_AUTH;
            else if (len > size - 12u)    st = MB_ERR_SIZE;
            else                          st = MB_AssetWrite(slot, off, data + 12u, len);
            struct __attribute__((packed)) { bin_hdr_t hdr; uint8_t slot; uint8_t st; } rep = {
                { 0x0755u, 2u }, slot, st
            };
            send_bin_reply(&rep, sizeof(rep));
            break;
        }
        case 0x0756u: { /* asset validate + reload */
            if (size < 1u) break;
            gSerialConfigCountDown_500ms = 12u;
            const uint8_t running = MB_GetRunningSlot();
            uint8_t slot = (data[0] == 0xFFu) ? running : data[0];
            uint8_t st;
            if (slot == running) {
                FW_ASSETS_Init(slot);
                st = FW_ASSETS_IsValid() ? MB_OK
                   : MB_AssetValidate(slot, FW_ASSETS_BuildId(), FW_ASSETS_PayloadSize(), NULL);
                gUpdateDisplay = true;
            } else {
                st = MB_AssetValidate(slot, NULL, 0u, NULL);
            }
            struct __attribute__((packed)) { bin_hdr_t hdr; uint8_t slot; uint8_t st; } rep = {
                { 0x0757u, 2u }, slot, st
            };
            send_bin_reply(&rep, sizeof(rep));
            break;
        }
        default:
            break;
    }
}

static void send_str(const char *s)
{
    VCP_SendReply(s, (uint32_t)strlen(s));
}

/* ---- Kenwood TS-480 CW CAT & K1-CW ASCII Utility Commands --------------- */
static void handle_ascii_cmd(const char *cmd)
{
    char rep[96];

    /* K1-CW Utility Commands (!...) */
    if (cmd[0] == '!') {
        if (strcmp(cmd, "!INFO") == 0) {
            sprintf(rep, "OK K1CW %s %s SLOT=%u BANK=%u CALL=%s FREQ=%u WPM=%u\r\n",
                    Version, BuildCommit, (unsigned)MB_GetRunningSlot(),
                    (unsigned)MB_GetActiveBank(), gCwCfg.my_call,
                    (unsigned)(gCwCfg.freq_10hz * 10u), (unsigned)gCwCfg.keyer.wpm);
            send_str(rep);
        } else if (strcmp(cmd, "!STATS") == 0) {
            const uint8_t c = gCwCfg.train.course % 5u;
            sprintf(rep, "OK COURSE=%u LESSON=%u WIN=%u/%u PCT=%u TOT=%u RIGHT=%u MIN=%u SES=%u QSO=%u STK=%u\r\n",
                    (unsigned)c, (unsigned)gCwProg.lesson[c],
                    (unsigned)gCwProg.win_n, 50u, (unsigned)MT_GetWindowPct(),
                    (unsigned)gCwProg.total_prompts, (unsigned)gCwProg.total_right,
                    (unsigned)gCwProg.total_minutes, (unsigned)gCwProg.total_sessions,
                    (unsigned)gCwProg.qso_completed, (unsigned)gCwProg.best_streak);
            send_str(rep);
        } else if (strcmp(cmd, "!HIST") == 0) {
            /* Speed tests, oldest first: accuracy %, pace WPM, recognition ms, right chars/min */
            const uint8_t n = (gCwLearn.hist_n < CW_HIST_MAX) ? (uint8_t)gCwLearn.hist_n : CW_HIST_MAX;
            for (uint8_t i = 0u; i < n; i++) {
                const cw_hist_t *e = &gCwLearn.hist[(uint16_t)(gCwLearn.hist_n - n + i) % CW_HIST_MAX];
                sprintf(rep, "HIST %u ACC=%u PACE=%u RT=%u CPM=%u\r\n",
                        (unsigned)(gCwLearn.hist_n - n + i + 1u), (unsigned)e->acc_pct,
                        (unsigned)e->pace_wpm, (unsigned)(e->rt20 * CW_RT_UNIT_MS), (unsigned)e->cpm);
                send_str(rep);
            }
            sprintf(rep, "OK HIST=%u TODAY=%u QSOCOPY=%u/%u\r\n", (unsigned)n,
                    (unsigned)gCwLearn.today_serial, (unsigned)gCwLearn.qso_right,
                    (unsigned)gCwLearn.qso_asked);
            send_str(rep);
        } else if (strncmp(cmd, "!CALL ", 6u) == 0) {
            strncpy(gCwCfg.my_call, cmd + 6u, sizeof(gCwCfg.my_call) - 1u);
            gCwCfg.my_call[sizeof(gCwCfg.my_call) - 1u] = '\0';
            (void)CW_StoreSaveSettings();
            send_str("OK CALL SAVED\r\n");
        } else if (strncmp(cmd, "!MEM ", 5u) == 0 && cmd[5] >= '1' && cmd[5] <= '8' && cmd[6] == ' ') {
            const uint8_t slot = (uint8_t)(cmd[5] - '1');
            strncpy(gCwCfg.memories[slot], cmd + 7u, CW_MEM_MAX_LEN - 1u);
            gCwCfg.memories[slot][CW_MEM_MAX_LEN - 1u] = '\0';
            (void)CW_StoreSaveSettings();
            send_str("OK MEM SAVED\r\n");
        } else if (strcmp(cmd, "!FILEBEGIN") == 0) {
            gCwFileBusy = true;
            gCwFileGen++;
            s_file_rx_len    = 0u;
            send_str("OK FILEBEGIN\r\n");
        } else if (strncmp(cmd, "!F ", 3u) == 0 && gCwFileBusy) {
            const char *chunk = cmd + 3u;
            while (*chunk && s_file_rx_len + 2u < sizeof(gCwFileBuf))
                gCwFileBuf[s_file_rx_len++] = *chunk++;
            if (s_file_rx_len + 1u < sizeof(gCwFileBuf))
                gCwFileBuf[s_file_rx_len++] = ' ';
            send_str("OK\r\n");
        } else if (strcmp(cmd, "!FILEEND") == 0 && gCwFileBusy) {
            gCwFileBusy = false;
            gCwFileBuf[s_file_rx_len] = '\0';
            (void)CW_StoreWriteFileText(gCwFileBuf, s_file_rx_len);
            sprintf(rep, "OK FILE SAVED %uB\r\n", (unsigned)s_file_rx_len);
            send_str(rep);
        } else if (strcmp(cmd, "!RESETPROG") == 0) {
            CW_StoreResetProgress();
            send_str("OK PROG RESET\r\n");
        } else if (strcmp(cmd, "!DSP") == 0) {
            const int16_t dbm = CW_RF_RssiToDbm(gTrxState.dec.rx_rssi_hdb, gCwCfg.freq_10hz);
            sprintf(rep, "OK PEAK=%u OFF=%+d SNR=%u LOCK=%u RSSI=%d\r\n",
                    (unsigned)gCwRxDsp.held_peak_hz,
                    (int)gCwRxDsp.held_offset_hz,
                    (unsigned)(gCwRxDsp.peak_snr_hdb / 2u),
                    gCwRxDsp.zero_beat_lock ? 1u : 0u,
                    (int)dbm);
            send_str(rep);
        } else if (strcmp(cmd, "!ZBT") == 0) {
            gUsbCatReq.zbt_pending = true;
            send_str("OK ZBT\r\n");
        } else if (strcmp(cmd, "!JACK") == 0) {
            cw_hw_diag_t d;
            const bool mic_on = CW_RF_IsMicActive();
            CW_RF_ReadDiag(mic_on, &d);
            sprintf(rep, "OK JACK=%u SIDE=%u PTT=%u ARM=%u MIC=%u R64=%u PEAK=%u\r\n",
                    (unsigned)d.jack_raw, (unsigned)d.side_raw,
                    d.ptt_raw ? 1u : 0u, d.jack_armed ? 1u : 0u,
                    mic_on ? 1u : 0u,
                    (unsigned)d.reg64_amp, (unsigned)d.reg64_peak);
            send_str(rep);
        } else {
            send_str("ERR UNKNOWN\r\n");
        }
        return;
    }

    /* Kenwood TS-480 CW CAT commands */
    if (strcmp(cmd, "ID") == 0) {
        send_str("ID020;");
    } else if (strcmp(cmd, "AI") == 0 || strncmp(cmd, "AI", 2u) == 0) {
        send_str("AI0;");
    } else if (strcmp(cmd, "PS") == 0) {
        send_str("PS1;");
    } else if (strcmp(cmd, "FA") == 0 || strcmp(cmd, "FB") == 0) {
        sprintf(rep, "%c%c%011u;", cmd[0], cmd[1], (unsigned)(gCwCfg.freq_10hz * 10u));
        send_str(rep);
    } else if (strncmp(cmd, "FA", 2u) == 0 && strlen(cmd) == 13u) {
        uint32_t hz = 0u;
        for (uint8_t i = 2u; i < 13u; i++) {
            if (cmd[i] < '0' || cmd[i] > '9') return;
            hz = hz * 10u + (uint32_t)(cmd[i] - '0');
        }
        const uint32_t f10 = hz / 10u;
        if (CW_RF_IsRxValid(f10)) {
            gCwCfg.freq_10hz = f10;
            gCwCfg.active_chan = 0xFFu;
            gUsbCatReq.freq_changed = true;
        }
    } else if (strcmp(cmd, "MD") == 0) {
        send_str("MD3;"); /* Always CW */
    } else if (strncmp(cmd, "MD", 2u) == 0) {
        /* CW-only firmware ignores non-CW mode switches */
    } else if (strcmp(cmd, "KS") == 0) {
        sprintf(rep, "KS%03u;", (unsigned)gCwCfg.keyer.wpm);
        send_str(rep);
    } else if (strncmp(cmd, "KS", 2u) == 0 && strlen(cmd) == 5u) {
        uint32_t w = (uint32_t)(cmd[2] - '0') * 100u + (uint32_t)(cmd[3] - '0') * 10u + (uint32_t)(cmd[4] - '0');
        if (w >= 5u && w <= 60u) {
            gCwCfg.keyer.wpm = (uint8_t)w;
            gUpdateDisplay = true;
        }
    } else if (strcmp(cmd, "KY") == 0) {
        send_str(gUsbCatReq.ky_pending ? "KY1;" : "KY0;");
    } else if (strncmp(cmd, "KY", 2u) == 0) {
        if (cmd[2] == '0' && cmd[3] == '\0') {
            gUsbCatReq.ky_abort   = true;
            gUsbCatReq.ky_pending = false;
        } else if (cmd[2] == ' ' && cmd[3] != '\0') {
            uint8_t len = (uint8_t)strlen(cmd + 3u);
            if (len > 28u) len = 28u;
            memcpy(gUsbCatReq.ky_text, cmd + 3u, len);
            gUsbCatReq.ky_text[len] = '\0';
            gUsbCatReq.ky_len       = len;
            gUsbCatReq.ky_pending   = true;
        }
    } else if (strcmp(cmd, "RX") == 0) {
        gUsbCatReq.ky_abort   = true;
        gUsbCatReq.ky_pending = false;
    } else if (strcmp(cmd, "SM0") == 0) {
        const uint16_t rssi = gTrxState.dec.rx_rssi_hdb;
        uint8_t s = (rssi > 100u) ? (uint8_t)((rssi - 100u) / 10u) : 0u;
        if (s > 15u) s = 15u;
        sprintf(rep, "SM0%04u;", (unsigned)s);
        send_str(rep);
    } else if (strcmp(cmd, "RT") == 0) {
        send_str(gCwCfg.rit_en ? "RT1;" : "RT0;");
    } else if (strcmp(cmd, "RT0") == 0 || strcmp(cmd, "RT1") == 0) {
        gCwCfg.rit_en = (cmd[2] == '1') ? 1u : 0u;
        if (!gCwCfg.rit_en) gCwCfg.rit_10hz = 0;
        gUsbCatReq.freq_changed = true;
    } else if (strcmp(cmd, "RC") == 0) {
        gCwCfg.rit_10hz = 0;
        gUsbCatReq.freq_changed = true;
    } else if (strcmp(cmd, "RU") == 0 || strcmp(cmd, "RD") == 0) {
        int32_t r = (int32_t)gCwCfg.rit_10hz + ((cmd[1] == 'U') ? 1 : -1);
        if (r < -200) r = -200;
        if (r >  200) r =  200;
        gCwCfg.rit_10hz = (int16_t)r;
        gUsbCatReq.freq_changed = true;
    } else if (strcmp(cmd, "IF") == 0) {
        const int16_t  rhz  = (int16_t)(gCwCfg.rit_10hz * 10);
        const uint16_t rabs = (uint16_t)((rhz < 0) ? -rhz : rhz);
        sprintf(rep, "IF%011u     %c%04u%u00000%u3000000 ;",
                (unsigned)(gCwCfg.freq_10hz * 10u),
                (rhz < 0) ? '-' : '+',
                (unsigned)rabs,
                gCwCfg.rit_en ? 1u : 0u,
                gTrxState.in_tx ? 1u : 0u);
        send_str(rep);
    }
}

static void feed_byte(uint8_t b)
{
    /* Binary F4HWN frame parser */
    if (s_bin_state == 0u) {
        if (b == 0xABu) {
            s_bin_state = 1u;
            return;
        }
    } else if (s_bin_state == 1u) {
        if (b == 0xCDu) { s_bin_state = 2u; return; }
        if (b == 0xABu) return;
        s_bin_state = 0u;
    } else if (s_bin_state == 2u) {
        s_bin_len   = b;
        s_bin_state = 3u;
        return;
    } else if (s_bin_state == 3u) {
        s_bin_len |= (uint16_t)((uint16_t)b << 8);
        if (s_bin_len > 256u) { s_bin_state = 0u; return; }
        s_bin_pos   = 0u;
        s_bin_state = 4u;
        return;
    } else if (s_bin_state == 4u) {
        s_bin_buf[s_bin_pos] = (uint8_t)(b ^ kObf[s_bin_pos & 15u]);
        s_bin_pos++;
        if (s_bin_pos >= s_bin_len + 2u)
            s_bin_state = 5u;
        return;
    } else if (s_bin_state == 5u) {
        s_bin_state = (b == 0xDCu) ? 6u : 0u;
        return;
    } else if (s_bin_state == 6u) {
        s_bin_state = 0u;
        if (b == 0xBAu) {
            const uint16_t rx_crc = rd_u16(s_bin_buf + s_bin_len);
            const uint16_t calc   = CRC_Calculate(s_bin_buf, s_bin_len);
            if (rx_crc == calc || rx_crc == 0xFFFFu)
                handle_bin_command(s_bin_buf, s_bin_len);
        }
        return;
    }

    /* ASCII CAT (terminated by ';') or K1-CW CLI (terminated by '\n' or '\r') */
    if (b == ';' || b == '\n' || b == '\r') {
        if (s_line_len > 0u) {
            s_line[s_line_len] = '\0';
            handle_ascii_cmd(s_line);
            s_line_len = 0u;
        }
    } else if (b >= 0x20u && b <= 0x7Eu) {
        if (s_line_len + 1u < sizeof(s_line))
            s_line[s_line_len++] = (char)b;
        else
            s_line_len = 0u;
    }
}

void USB_ProtoService(void)
{
    uint32_t wp = VCP_RxBufPointer;
    __COMPILER_BARRIER();
    uint32_t guard = 0u;
    while (s_rx_read != wp && guard++ < VCP_RX_BUF_SIZE) {
        const uint8_t b = VCP_RxBuf[s_rx_read];
        s_rx_read = (s_rx_read + 1u) % VCP_RX_BUF_SIZE;
        feed_byte(b);
    }
}

void USB_ProtoSendCwChar(bool is_tx, char ch)
{
    if (!VCP_IsConnected() || SerialConfigInProgress())
        return;
    if (gCwCfg.serial_out == 0u) return;
    if (is_tx  && gCwCfg.serial_out == 2u) return;
    if (!is_tx && gCwCfg.serial_out == 1u) return;
    VCP_Send(&ch, 1u);
}
