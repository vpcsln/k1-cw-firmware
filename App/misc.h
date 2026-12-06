#ifndef MISC_H
#define MISC_H

#include <stdbool.h>
#include <stdint.h>

#ifndef ARRAY_SIZE
#define ARRAY_SIZE(x) (sizeof(x) / sizeof((x)[0]))
#endif

#ifndef MIN
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#endif

#ifndef MAX
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#endif

#ifndef SWAP
#define SWAP(a, b) do { typeof(a) _t = (a); (a) = (b); (b) = _t; } while (0)
#endif

#ifndef __COMPILER_BARRIER
#define __COMPILER_BARRIER() __asm volatile ("" ::: "memory")
#endif

#define IS_FREQ_VALID(f) ((f) >= 1800000u && (f) <= 130000000u)

extern bool          gUpdateDisplay;
extern bool          gUpdateStatus;
extern bool          gEnableSpeaker;
extern bool          gK5startup;
extern uint8_t       gSetting_set_inv;
extern uint8_t       gSetting_set_ctr;
extern uint8_t       gSetting_battery_text;
extern bool          gF_LOCK;

extern volatile bool     gNextTimeslice;
extern volatile bool     gNextTimeslice40ms;
extern volatile bool     gNextTimeslice_500ms;
extern volatile uint16_t boot_counter_10ms;
extern volatile uint16_t gSerialConfigCountDown_500ms;

static inline bool SerialConfigInProgress(void)
{
    return gSerialConfigCountDown_500ms != 0u;
}

#endif
