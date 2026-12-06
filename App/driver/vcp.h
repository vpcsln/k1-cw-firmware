#ifndef DRIVER_VCP_H
#define DRIVER_VCP_H

#include <stdbool.h>
#include <stdint.h>

#define VCP_RX_BUF_SIZE 256u

extern uint8_t           VCP_RxBuf[VCP_RX_BUF_SIZE];
extern volatile uint32_t VCP_RxBufPointer;

void VCP_Init(void);
void VCP_Send(const void *buf, uint32_t len);
void VCP_SendReply(const void *buf, uint32_t len);
bool VCP_IsConnected(void);

#endif
