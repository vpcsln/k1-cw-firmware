#ifndef FUNCTIONS_H
#define FUNCTIONS_H

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    FUNCTION_FOREGROUND = 0,
    FUNCTION_TRANSMIT,
    FUNCTION_RECEIVE,
    FUNCTION_MONITOR,
    FUNCTION_POWER_SAVE
} FUNCTION_Type_t;

extern FUNCTION_Type_t gCurrentFunction;

#endif
