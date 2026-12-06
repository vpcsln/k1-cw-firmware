#include "misc.h"

bool          gUpdateDisplay        = false;
bool          gUpdateStatus         = false;
bool          gEnableSpeaker        = false;
bool          gK5startup            = false;
uint8_t       gSetting_set_inv      = 0u;
uint8_t       gSetting_set_ctr      = 10u; /* EV = 21 + 10 = 31 */
uint8_t       gSetting_battery_text = 2u;  /* percentage */
bool          gF_LOCK               = false;

volatile bool     gNextTimeslice               = false;
volatile bool     gNextTimeslice40ms           = false;
volatile bool     gNextTimeslice_500ms         = false;
volatile uint16_t boot_counter_10ms            = 0u;
volatile uint16_t gSerialConfigCountDown_500ms = 0u;
