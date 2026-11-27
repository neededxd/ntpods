// SPDX-License-Identifier: GPL-3.0-only
// Optional Windows controls. All Bluetooth calls stay in main-loop context.
#include "ntpods_control.h"
#include "ntpods_protocol.h"
#include "btstack/btstack_aacp.h"
#include "btstack/btstack_avdtp_source.h"
#include "pico/cyw43_arch.h"
#include "hardware/sync.h"
#include "tinyusb/debug_cdc.h"
#include <stdio.h>
#include <string.h>

#define LINE_SIZE 96
#define QUEUE_SIZE 4
static char input[LINE_SIZE];
static unsigned input_length;
static bool discard_line;
static char commands[QUEUE_SIZE][LINE_SIZE];
static volatile unsigned queue_head, queue_tail;
static volatile bool input_error;

void ntpods_control_rx(uint8_t byte) {
    if (byte == '\r') return;
    if (byte == '\n') {
        if (discard_line) input_error = true;
        else if (input_length) {
            unsigned next = (queue_head + 1) % QUEUE_SIZE;
            if (next == queue_tail) input_error = true;
            else {
                input[input_length] = 0;
                memcpy(commands[queue_head], input, input_length + 1);
                queue_head = next;
            }
        }
        input_length = 0;
        discard_line = false;
    } else if (!discard_line) {
        if (byte < 32 || byte > 126 || input_length + 1 >= LINE_SIZE) {
            discard_line = true;
        } else input[input_length++] = (char)byte;
    }
}

static void ack(const char *cmd, bool ok, const char *error) {
    // All strings are fixed firmware literals, never unchecked host input.
    char line[160];
    int length = snprintf(line, sizeof(line), "@NTPODS {\"event\":\"ack\",\"cmd\":\"%s\",\"ok\":%s,\"error\":\"%s\"}",
                          cmd, ok ? "true" : "false", error);
    if (length > 0 && (size_t)length < sizeof(line)) debug_cdc_write_line(line);
}

void ntpods_control_task(void) {
    char line[LINE_SIZE];
    bool have_line = false;
    uint32_t saved = save_and_disable_interrupts();
    bool overflow = input_error;
    input_error = false;
    if (queue_tail != queue_head) {
        memcpy(line, commands[queue_tail], LINE_SIZE);
        queue_tail = (queue_tail + 1) % QUEUE_SIZE;
        have_line = true;
    }
    restore_interrupts(saved);
    if (overflow) ack("invalid", false, "input_overflow");
    if (!have_line) return;
    ntpods_command command;
    if (!ntpods_parse_command(line, &command)) {
        ack("invalid", false, "invalid_command");
        return;
    }

    async_context_t *ctx = cyw43_arch_async_context();
    async_context_acquire_lock_blocking(ctx);
    switch (command.kind) {
        case NTPODS_STATUS: {
            ntpods_telemetry status;
            aacp_get_telemetry(&status);
            char line[288];
            int length = snprintf(line, sizeof(line), "@NTPODS {\"event\":\"status\",\"protocol\":1,\"firmware\":\"ntpods-pico2w-0.1.0\","
                   "\"connected\":%s,\"aacp\":%s,\"mic\":%s,\"anc\":%d,"
                   "\"left\":%d,\"right\":%d,\"case\":%d}",
                   get_a2dp_connected_flag() ? "true" : "false",
                   aacp_is_connected() ? "true" : "false",
                   aacp_mic_active() ? "true" : "false", status.anc,
                   status.left, status.right, status.case_level);
            if (length > 0 && (size_t)length < sizeof(line)) debug_cdc_write_line(line);
            break;
        }
        case NTPODS_ANC: {
            bool ok = aacp_set_anc(command.mode);
            ack("anc", ok, ok ? "" : "channel_not_ready_or_busy");
            break;
        }
        case NTPODS_PAIR:
            avdtp_disconnect_and_scan();
            ack("pair", true, "");
            break;
        case NTPODS_RECONNECT:
            if (!get_a2dp_connected_flag()) avdtp_source_establish_stream();
            ack("reconnect", true, "");
            break;
        default: break;
    }
    async_context_release_lock(ctx);
}
