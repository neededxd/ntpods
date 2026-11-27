// SPDX-License-Identifier: GPL-3.0-only
#ifndef NTPODS_AACELD_PACKETIZER_H
#define NTPODS_AACELD_PACKETIZER_H

#include <stdint.h>
#include <stddef.h>
#include <string.h>

enum { AACELD_APPEND_INVALID = -1, AACELD_APPEND_FULL = 0, AACELD_APPEND_OK = 1 };

// The encoder can produce a larger access unit than its average CBR size. Check
// the actual bytes before writing either the Apple header or the access unit.
// FULL leaves all state unchanged so the caller can carry the unit to the next
// packet, preserving both encoder overlap state and the 12-bit frame sequence.
static inline int aaceld_append_access_unit(uint8_t *packet, size_t capacity,
        uint16_t *used, uint16_t *frames, uint16_t *sequence,
        const uint8_t *unit, uint16_t size, uint16_t payload_limit) {
    if (!size || size > 0x0fff || payload_limit > capacity ||
        *used > payload_limit || (size_t)size + 4 > payload_limit) {
        return AACELD_APPEND_INVALID;
    }
    if ((size_t)size + 4 > payload_limit - *used) return AACELD_APPEND_FULL;
    uint16_t offset = *used;
    packet[offset] = (uint8_t)(0xb0 | ((*sequence >> 8) & 0x0f));
    packet[offset + 1] = (uint8_t)*sequence;
    packet[offset + 2] = (uint8_t)(0x10 | ((size >> 8) & 0x0f));
    packet[offset + 3] = (uint8_t)size;
    memcpy(packet + offset + 4, unit, size);
    *used = (uint16_t)(offset + 4 + size);
    *frames += 1;
    *sequence = (uint16_t)((*sequence + 1) & 0x0fff);
    return AACELD_APPEND_OK;
}

#endif
