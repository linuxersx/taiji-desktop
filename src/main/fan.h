// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef TAIJI_FAN_H
#define TAIJI_FAN_H

#include <stdbool.h>
#include <stddef.h>

typedef struct {
    bool available;
    char path[512];
    int pwm;             /* 0..255 */
    int enable;          /* pwm1_enable */
    int original_pwm;
    int original_enable;
    int percent;         /* 0..100 */
    int temp_c;          /* -1 = unknown */
    bool manual;
} FanState;

void fan_init(FanState *out);
void fan_poll(FanState *out);
bool fan_set_percent(FanState *out, int percent, char *error, size_t error_size);
bool fan_set_auto(FanState *out, char *error, size_t error_size);
bool fan_restore(FanState *out, char *error, size_t error_size);

#endif
