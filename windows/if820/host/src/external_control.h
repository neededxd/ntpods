// SPDX-License-Identifier: GPL-3.0-only
#ifndef NTPODS_EXTERNAL_CONTROL_H
#define NTPODS_EXTERNAL_CONTROL_H
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
bool external_control_start(bool enabled);
void external_control_stop(void);
bool external_control_enabled(void);
void external_control_packet(bool att, const uint8_t *data, uint16_t size);
uint32_t external_control_drops(void);
FILE *external_control_output(void);
void external_control_printf(const char *format, ...);
// Only use with allowlisted setup/status/counter messages, never raw packets,
// addresses, link keys, health values or audio data.
void external_control_diagnostic(const char *format, ...);
uint32_t external_control_diagnostic_drops(void);
#endif
