#ifndef USB_PROTO_H
#define USB_PROTO_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    bool     freq_changed;
    bool     zbt_pending;
    bool     ky_pending;
    bool     ky_abort;
    char     ky_text[32];
    uint8_t  ky_len;
} usb_cat_req_t;

extern usb_cat_req_t gUsbCatReq;

void USB_ProtoInit(void);
void USB_ProtoService(void);
void USB_ProtoSendCwChar(bool is_tx, char ch);

#endif
