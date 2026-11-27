// SPDX-License-Identifier: GPL-3.0-only
#ifndef NTPODS_CONTROL_H
#define NTPODS_CONTROL_H
#include <stdint.h>
// Producer: USB task/IRQ only. Consumer: normal main-loop context only.
void ntpods_control_rx(uint8_t byte);
void ntpods_control_task(void);
#endif
