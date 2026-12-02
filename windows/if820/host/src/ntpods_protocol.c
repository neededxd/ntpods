// SPDX-License-Identifier: GPL-3.0-only
// Battery/ANC wire layouts adapted from arctumn/ntpods windows/daemon/src/aap.rs.
#include "ntpods_protocol.h"
#include "microphone_gain.h"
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
static bool bool_value(const char **p, bool *out) {
    skip_space(p);
    if (strncmp(*p,"true",4)==0) { *out=true; *p+=4; return true; }
    if (strncmp(*p,"false",5)==0) { *out=false; *p+=5; return true; }
    return false;
}
static bool signed_setting_value(const char **p, int *out) {
    skip_space(p);
    bool negative = **p == '-';
    if (negative) ++*p;
    if (**p < '0' || **p > '9') return false;
    if (**p == '0' && (*p)[1] >= '0' && (*p)[1] <= '9') return false;
    unsigned value = 0;
    do { value = value * 10 + (unsigned)(*(*p)++ - '0'); if (value > 300) return false; }
    while (**p >= '0' && **p <= '9');
    *out = negative ? -(int)value : (int)value;
    return true;
}
static int hex_digit(char c) {
    if (c>='0' && c<='9') return c-'0';
    if (c>='a' && c<='f') return c-'a'+10;
    if (c>='A' && c<='F') return c-'A'+10;
    return -1;
}
static bool hex_value(const char **p, ntpods_command *command) {
    skip_space(p);
    if (*(*p)++!='"') return false;
    while (**p && **p!='"') {
        int high=hex_digit(*(*p)++);
        if (high<0 || !**p) return false;
        int low=hex_digit(*(*p)++);
        if (low<0 || command->size>=NTPODS_CONTROL_MAX) return false;
        command->data[command->size++]=(uint8_t)(high*16+low);
    }
    if (**p!='"' || !command->size) return false;
    ++*p;
    return true;
}
bool ntpods_parse_command(const char *line, ntpods_command *command) {
    if (!line || !command) return false;
    memset(command,0,sizeof(*command));
    const char *p = line;
    enum { CMD=1, MODE=2, ENABLED=4, CHANNEL=8, DATA=16, AUTO=32, MANUAL=64, ID=128, VOLUME=256, DB=512,
        LOW_CUT=1024, COMPRESSOR=2048, THRESHOLD=4096, RATIO=8192, ISOLATION=16384 };
    unsigned seen=0;
    char name[16] = {0};
    skip_space(&p);
    if (*p++ != '{') return false;
    for (unsigned int fields = 0; fields < 7; ++fields) {
        char key[16];
        if (!string_value(&p, key, sizeof(key))) return false;
        skip_space(&p);
        if (*p++ != ':') return false;
        unsigned bit=0;
        if (strcmp(key, "cmd") == 0) bit=CMD;
        else if (strcmp(key,"mode")==0) bit=MODE;
        else if (strcmp(key,"enabled")==0) bit=ENABLED;
        else if (strcmp(key,"channel")==0) bit=CHANNEL;
        else if (strcmp(key,"data")==0) bit=DATA;
        else if (strcmp(key,"auto")==0) bit=AUTO;
        else if (strcmp(key,"manual")==0) bit=MANUAL;
        else if (strcmp(key,"id")==0) bit=ID;
        else if (strcmp(key,"volume")==0) bit=VOLUME;
        else if (strcmp(key,"db")==0) bit=DB;
        else if (strcmp(key,"low_cut_hz")==0) bit=LOW_CUT;
        else if (strcmp(key,"compressor")==0) bit=COMPRESSOR;
        else if (strcmp(key,"threshold_db")==0) bit=THRESHOLD;
        else if (strcmp(key,"ratio")==0) bit=RATIO;
        else if (strcmp(key,"isolation")==0) bit=ISOLATION;
        if (!bit || (seen&bit)) return false;
        seen|=bit;
        if (bit==CMD) {
            if (!string_value(&p, name, sizeof(name))) return false;
        } else if (bit==MODE) {
            skip_space(&p);
            if (*p < '1' || *p > '4') return false;
            command->mode = (uint8_t)(*p++ - '0');
        } else if (bit==ENABLED) { if (!bool_value(&p,&command->enabled)) return false; }
        else if (bit==AUTO) { if (!bool_value(&p,&command->automatic)) return false; }
        else if (bit==MANUAL) { if (!bool_value(&p,&command->manual)) return false; }
        else if (bit==COMPRESSOR) { if (!bool_value(&p,&command->mic_effects.compressor)) return false; }
        else if (bit==ISOLATION) { if (!bool_value(&p,&command->mic_effects.isolation)) return false; }
        else if (bit==LOW_CUT || bit==THRESHOLD || bit==RATIO) {
            int value; if (!signed_setting_value(&p, &value)) return false;
            if (bit==LOW_CUT) { if (value<0 || value>300) return false; command->mic_effects.low_cut_hz=(unsigned)value; }
            else if (bit==THRESHOLD) { if (value < -40 || value > 0) return false; command->mic_effects.threshold_db=value; }
            else { if (value<1 || value>10) return false; command->mic_effects.ratio=(unsigned)value; }
        }
        else if (bit==DATA) { if (!hex_value(&p,command)) return false; }
        else if (bit==CHANNEL) {
            char channel[8]; if (!string_value(&p,channel,sizeof(channel))) return false;
            if (!strcmp(channel,"att")) command->att=true;
            else if (strcmp(channel,"aacp")) return false;
        } else if (bit==ID || bit==VOLUME || bit==DB) {
            skip_space(&p); if (*p<'0'||*p>'9') return false;
            if (*p=='0' && p[1]>='0' && p[1]<='9') return false;
            uint64_t id=0;
            do { id=id*10+(unsigned)(*p++-'0'); if (id>UINT32_MAX) return false; } while (*p>='0'&&*p<='9');
            if(bit==ID){command->id=(uint32_t)id; command->have_id=true;}
            else if(bit==DB){if(id>MICROPHONE_GAIN_MAX_DB)return false;command->mic_gain_db=(uint8_t)id;}
            else {if(id>127)return false;command->volume=(uint8_t)id;command->have_volume=true;}
        }
        skip_space(&p);
        if (*p == '}') { ++p; break; }
        if (*p++ != ',' || fields == 6) return false;
    }
    skip_space(&p);
    if (*p || !(seen&CMD)) return false;
    seen&=~ID;
    if (strcmp(name, "anc") == 0) {
        if (seen!=(CMD|MODE)) return false;
        command->kind = NTPODS_ANC;
    } else if (strcmp(name, "heart_rate") == 0) {
        if (seen!=(CMD|ENABLED)) return false;
        command->kind = NTPODS_HEART_RATE;
    } else if (!strcmp(name,"raw_send")) {
        if (seen!=(CMD|CHANNEL|DATA)) return false;
        command->kind=NTPODS_RAW_SEND;
    } else if (!strcmp(name,"volume_sync")) {
        if(seen!=(CMD|ENABLED)&&(!command->enabled||seen!=(CMD|ENABLED|VOLUME)))return false;
        command->kind=NTPODS_VOLUME_SYNC;
    } else if (!strcmp(name,"volume")) {
        if(seen!=(CMD|VOLUME))return false;
        command->kind=NTPODS_VOLUME;
    } else if (!strcmp(name,"mic_mode")) {
        if (seen!=(CMD|AUTO|MANUAL)) return false;
        command->kind=NTPODS_MIC_MODE;
    } else if (!strcmp(name,"mic_gain")) {
        if (seen!=(CMD|DB)) return false;
        command->kind=NTPODS_MIC_GAIN;
    } else if (!strcmp(name,"mic_effects")) {
        if (seen!=(CMD|LOW_CUT|COMPRESSOR|THRESHOLD|RATIO|ISOLATION) ||
            !microphone_effects_valid(&command->mic_effects)) return false;
        command->kind=NTPODS_MIC_EFFECTS;
    } else {
        if (seen!=CMD) return false;
        if (strcmp(name, "status") == 0) command->kind = NTPODS_STATUS;
        else if (strcmp(name, "pair") == 0) command->kind = NTPODS_PAIR;
        else if (strcmp(name, "repair_pairing") == 0) command->kind = NTPODS_REPAIR_PAIRING;
        else if (strcmp(name, "reconnect") == 0) command->kind = NTPODS_RECONNECT;
        else if (strcmp(name, "disconnect") == 0) command->kind = NTPODS_DISCONNECT;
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
