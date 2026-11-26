// SPDX-License-Identifier: GPL-3.0-only
#include "../firmware/src/ntpods_protocol.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static void commands(void) {
    ntpods_command cmd;
    assert(ntpods_parse_command("{\"cmd\":\"status\"}", &cmd) && cmd.kind == NTPODS_STATUS);
    assert(ntpods_parse_command(" { \"mode\" : 4, \"cmd\" : \"anc\" } ", &cmd));
    assert(cmd.kind == NTPODS_ANC && cmd.mode == 4);
    assert(ntpods_parse_command("{\"cmd\":\"pair\"}", &cmd) && cmd.kind == NTPODS_PAIR);
    assert(ntpods_parse_command("{\"cmd\":\"reconnect\"}", &cmd) && cmd.kind == NTPODS_RECONNECT);
    for (int mode = 1; mode <= 4; ++mode) {
        char text[40];
        snprintf(text, sizeof(text), "{\"cmd\":\"anc\",\"mode\":%d}", mode);
        assert(ntpods_parse_command(text, &cmd) && cmd.mode == mode);
    }
    const char *bad[] = {
        "", "{", "{}", "[]", "null", "{\"cmd\":\"status\"", "{\"cmd\":\"anc\"}",
        "{\"cmd\":\"anc\",\"mode\":0}", "{\"cmd\":\"anc\",\"mode\":5}",
        "{\"cmd\":\"anc\",\"mode\":11}", "{\"cmd\":\"anc\",\"mode\":1.0}",
        "{\"cmd\":\"anc\",\"mode\":\"2\"}", "{\"cmd\":\"anc\",\"mode\":-1}",
        "{\"cmd\":\"status\",\"mode\":1}", "{\"cmd\":\"pair\",\"cmd\":\"status\"}",
        "{\"cmd\":\"anc\",\"mode\":2,\"mode\":3}", "{\"cmd\":\"status\"}garbage",
        "{\"cmd\":\"status\",}", "{\"cmd\":\"status\",\"extra\":1}",
        "{\"cmd\":\"really-long-command-name\"}", "{\"cmd\":\"st\\u0061tus\"}"
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i) {
        if (ntpods_parse_command(bad[i], &cmd)) { fprintf(stderr, "accepted: %s\n", bad[i]); assert(0); }
    }
    const char *valid = "{\"cmd\":\"anc\",\"mode\":2}";
    for (size_t n = 0; n < strlen(valid); ++n) {
        char truncated[64] = {0};
        memcpy(truncated, valid, n);
        assert(!ntpods_parse_command(truncated, &cmd));
    }
}

static void telemetry(void) {
    ntpods_telemetry state;
    ntpods_reset_telemetry(&state);
    assert(state.left == -1 && state.right == -1 && state.case_level == -1 && !state.anc);
    const uint8_t battery[] = {4,0,4,0,4,0,3, 2,0,70,2,0, 4,0,81,1,0, 8,0,52,5,0};
    for (size_t n = 0; n < sizeof(battery) - 1; ++n) {
        ntpods_update_telemetry(&state, battery, n);
        assert(state.right == -1 && state.left == -1 && state.case_level == -1);
    }
    ntpods_update_telemetry(&state, battery, sizeof(battery));
    assert(state.right == 70 && state.left == 81 && state.case_level == 52);
    const uint8_t absent[] = {4,0,4,0,4,0,3, 2,0,70,4,0, 4,0,255,2,0, 8,0,101,2,0};
    ntpods_update_telemetry(&state, absent, sizeof(absent));
    assert(state.right == -1 && state.left == -1 && state.case_level == -1);
    const uint8_t anc[] = {4,0,4,0,9,0,13,3};
    ntpods_update_telemetry(&state, anc, sizeof(anc));
    assert(state.anc == 3);
    const uint8_t invalid_anc[] = {4,0,4,0,9,0,13,99};
    ntpods_update_telemetry(&state, invalid_anc, sizeof(invalid_anc));
    assert(state.anc == 3);
    const uint8_t short_battery[] = {4,0,4,0,4,0,255};
    ntpods_update_telemetry(&state, short_battery, sizeof(short_battery));
    assert(state.right == -1 && state.anc == 3);
    ntpods_reset_telemetry(&state);
    assert(!state.anc);
}

int main(void) {
    commands();
    telemetry();
    // Deterministic malformed-input stress: bounded arrays, arbitrary bytes.
    uint32_t random = 12345;
    for (unsigned run = 0; run < 100000; ++run) {
        char text[96];
        uint8_t packet[96];
        size_t n = run % 95;
        for (size_t i = 0; i < n; ++i) {
            random = random * 1664525u + 1013904223u;
            text[i] = (char)(32 + (random % 95));
            packet[i] = (uint8_t)(random >> 24);
        }
        text[n] = 0;
        ntpods_command cmd;
        ntpods_telemetry state;
        ntpods_reset_telemetry(&state);
        (void)ntpods_parse_command(text, &cmd);
        ntpods_update_telemetry(&state, packet, n);
        assert(state.left >= -1 && state.left <= 100);
        assert(state.anc >= 0 && state.anc <= 4);
    }
    puts("Protocol tests passed (commands, truncation, telemetry, 100000 malformed inputs).");
    return 0;
}
