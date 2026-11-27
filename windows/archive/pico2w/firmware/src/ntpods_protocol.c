// SPDX-License-Identifier: GPL-3.0-only
// Battery/ANC wire layouts adapted from arctumn/ntpods windows/daemon/src/aap.rs.
#include "ntpods_protocol.h"
#include <string.h>

static void skip_space(const char **p) {
    while (**p == ' ' || **p == '\t' || **p == '\r' || **p == '\n') ++*p;
}
static bool string_value(const char **p, char *out, size_t capacity) {
    skip_space(p);
    if (**p != '"') return false;
    ++*p;
    size_t length = 0;
    while (**p && **p != '"') {
        unsigned char c = (unsigned char)**p;
        if (c < 32 || c > 126 || c == '\\' || length + 1 >= capacity) return false;
        out[length++] = *(*p)++;
    }
    if (**p != '"') return false;
    ++*p;
    out[length] = 0;
    return true;
}
bool ntpods_parse_command(const char *line, ntpods_command *command) {
    if (!line || !command) return false;
    command->kind = NTPODS_INVALID;
    command->mode = 0;
    const char *p = line;
    bool have_cmd = false, have_mode = false;
    char name[16] = {0};
    skip_space(&p);
    if (*p++ != '{') return false;
    for (unsigned int fields = 0; fields < 2; ++fields) {
        char key[8];
        if (!string_value(&p, key, sizeof(key))) return false;
        skip_space(&p);
        if (*p++ != ':') return false;
        if (strcmp(key, "cmd") == 0 && !have_cmd) {
            if (!string_value(&p, name, sizeof(name))) return false;
            have_cmd = true;
        } else if (strcmp(key, "mode") == 0 && !have_mode) {
            skip_space(&p);
            if (*p < '1' || *p > '4') return false;
            command->mode = (uint8_t)(*p++ - '0');
            have_mode = true;
        } else return false;
        skip_space(&p);
        if (*p == '}') { ++p; break; }
        if (*p++ != ',' || fields == 1) return false;
    }
    skip_space(&p);
    if (*p || !have_cmd) return false;
    if (strcmp(name, "anc") == 0) {
        if (!have_mode) return false;
        command->kind = NTPODS_ANC;
    } else {
        if (have_mode) return false;
        if (strcmp(name, "status") == 0) command->kind = NTPODS_STATUS;
        else if (strcmp(name, "pair") == 0) command->kind = NTPODS_PAIR;
        else if (strcmp(name, "reconnect") == 0) command->kind = NTPODS_RECONNECT;
        else return false;
    }
    return true;
}
void ntpods_reset_telemetry(ntpods_telemetry *state) {
    state->left = state->right = state->case_level = -1;
    state->anc = 0;
}
void ntpods_update_telemetry(ntpods_telemetry *state, const uint8_t *data, size_t size) {
    static const uint8_t header[] = {4, 0, 4, 0};
    if (!state || !data || size < 7 || memcmp(data, header, 4) || data[5] != 0) return;
    if (data[4] == 9 && size >= 8 && data[6] == 0x0d) {
        if (data[7] >= 1 && data[7] <= 4) state->anc = data[7];
    } else if (data[4] == 4) {
        // Require all advertised records before applying any update.
        const size_t count = data[6];
        if (count && size < 7 + (count - 1) * 5 + 4) return;
        for (size_t i = 0; i < count; ++i) {
            const uint8_t *record = data + 7 + i * 5;
            int level = record[3] == 4 || record[2] > 100 ? -1 : record[2];
            switch (record[0]) {
                case 2: state->right = level; break;
                case 4: state->left = level; break;
                case 8: state->case_level = level; break;
                default: break;
            }
        }
    }
}
