// SPDX-License-Identifier: GPL-3.0-only
// RTBuddy heart-rate protocol and validity rules adapted from arctumn/ntpods
// windows/daemon/src/{aap,hr}.rs, and LibrePods PR #702. See reference/ntpods.
// This is a Classic AACP service on the existing authenticated L2CAP channel.
#include "heart_rate.h"
#include <limits.h>
#include <stdio.h>
#include <string.h>

#define HR_HEADER_SIZE 12u
#define HR_MAX_PAYLOAD 16384u
#define HR_MAX_FIELDS 96u
#define HR_MAX_MESSAGES 128u
#define HR_MAX_DEPTH 3u
#define HR_MAX_COMMANDS 16u
#define HR_MAX_CANDIDATES 12u
#define HR_STALE_MS 5000u
#define HR_RETRY_MS 12000u
#define HR_SEND_RETRIES 10u

static const uint8_t prefix[10] = {4,0,4,0,0x17,0,0,0,0x10,0};
static const uint8_t connect0[16] = {0,0,0,0,1,0,3,0,0,0,0,0,0,0,0,0};
static const uint8_t caps0[7] = {4,0,0,0,1,0,0};
static const uint8_t connect4[16] = {0,0,4,0,1,0,3,0,0,0,0,0,0,0,0,0};
static const uint8_t caps4[7] = {4,0,4,0,1,0,0};
static const uint8_t tails[6][3] = {
    {0x10,0,0}, {0x10,0,0x80}, {0x20,0,0},
    {0x20,0x80,0}, {0x20,2,0x80}, {0x20,0x82,0x80}
};
typedef enum {DISABLED, CONNECTING, WARMING, STREAMING, UNAVAILABLE, FAILED} hr_state;
typedef enum {
    IDLE, CONNECT0, CAPS0, CONNECT4, CAPS4, ENABLE, START84, START19,
    WAIT_SAMPLE, BACKOFF, STOP84, STOP19, DISABLE
} hr_phase;
typedef struct {
    heart_rate_send_fn send;
    bool enabled, connected, sample_seen, stream_was_live;
    hr_state state;
    hr_phase phase;
    uint8_t sequence, attempts, send_failures;
    int bpm, confidence;
    uint32_t now, due, sample_ms, carry_ms;
    size_t used, target;
    uint8_t carry[HR_MAX_PAYLOAD + HR_HEADER_SIZE];
} hr_context;
static hr_context hr;

typedef struct {
    uint32_t number;
    uint8_t wire;
    uint64_t value;
    const uint8_t *bytes;
    size_t size;
} proto_field;
typedef struct {
    unsigned messages, commands;
    int bpm, confidence;
} decode_context;
typedef struct {const uint8_t *bytes; size_t size;} payload_slice;

static bool reached(uint32_t now, uint32_t deadline) {
    return (int32_t)(now - deadline) >= 0;
}
static bool read_varint(const uint8_t *data, size_t size, size_t *offset, uint64_t *value) {
    *value = 0;
    for (unsigned i = 0; i < 10 && *offset < size; ++i) {
        uint8_t byte = data[(*offset)++];
        if (i == 9 && byte > 1) return false;
        *value |= (uint64_t)(byte & 0x7f) << (i * 7);
        if (!(byte & 0x80)) return true;
    }
    return false;
}
static bool parse_proto(const uint8_t *data, size_t size, proto_field *fields, size_t *count,
                        decode_context *context) {
    if (size > HR_MAX_PAYLOAD || !context->messages) return false;
    --context->messages;
    *count = 0;
    size_t offset = 0;
    while (offset < size) {
        uint64_t key, length;
        if (*count == HR_MAX_FIELDS || !read_varint(data,size,&offset,&key) ||
            (key >> 3) == 0 || (key >> 3) > 4096) return false;
        proto_field *f = &fields[(*count)++];
        memset(f,0,sizeof(*f));
        f->number = (uint32_t)(key >> 3);
        f->wire = (uint8_t)(key & 7);
        switch (f->wire) {
            case 0:
                if (!read_varint(data,size,&offset,&f->value)) return false;
                break;
            case 1: case 5:
                f->size = f->wire == 1 ? 8u : 4u;
                if (f->size > size-offset) return false;
                f->bytes = data+offset; offset += f->size;
                break;
            case 2:
                if (!read_varint(data,size,&offset,&length) || length > size-offset) return false;
                f->bytes = data+offset; f->size = (size_t)length; offset += f->size;
                break;
            default: return false;
        }
    }
    return true;
}
static uint64_t first_varint(const proto_field *fields, size_t count, uint32_t number) {
    for (size_t i=0;i<count;++i) if (fields[i].number==number && fields[i].wire==0) return fields[i].value;
    return UINT64_MAX;
}
static bool valid_payload(const uint8_t *data, size_t size, decode_context *context) {
    if (size!=18 || data[1]<30 || data[1]>220 || data[2]<128) return false;
    for (unsigned i=0;i<6;++i) if (!memcmp(data+15,tails[i],3)) {
        context->bpm=data[1]; context->confidence=data[2]; return true;
    }
    return false;
}
static bool collect_payloads(const uint8_t *data, size_t size, unsigned depth,
                             payload_slice *candidates, unsigned *candidate_count,
                             decode_context *context) {
    if (*candidate_count>=HR_MAX_CANDIDATES) return false;
    bool duplicate=false;
    for (unsigned i=0;i<*candidate_count;++i)
        if (candidates[i].size==size && !memcmp(candidates[i].bytes,data,size)) duplicate=true;
    if (!duplicate) {
        candidates[*candidate_count].bytes=data;
        candidates[(*candidate_count)++].size=size;
        if (valid_payload(data,size,context)) return true;
    }
    if (depth>=HR_MAX_DEPTH || !context->messages) return false;
    proto_field fields[HR_MAX_FIELDS]; size_t count;
    if (!parse_proto(data,size,fields,&count,context)) return false;
    for (size_t i=0;i<count && *candidate_count<HR_MAX_CANDIDATES;++i)
        if (fields[i].wire==2 && collect_payloads(fields[i].bytes,fields[i].size,depth+1,
                                                candidates,candidate_count,context)) return true;
    return false;
}
static bool collect_commands(const uint8_t *data, size_t size, unsigned depth, decode_context *context) {
    if (depth>HR_MAX_DEPTH || context->commands>=HR_MAX_COMMANDS || !context->messages) return false;
    proto_field fields[HR_MAX_FIELDS]; size_t count;
    if (!parse_proto(data,size,fields,&count,context)) return false;
    uint64_t service=first_varint(fields,count,1);
    if (service==19 || service==20 || service==84) {
        ++context->commands;
        payload_slice candidates[HR_MAX_CANDIDATES]; unsigned candidate_count=0;
        for (size_t i=0;i<count && candidate_count<HR_MAX_CANDIDATES;++i)
            if (fields[i].number==3 && fields[i].wire==2 &&
                collect_payloads(fields[i].bytes,fields[i].size,0,candidates,&candidate_count,context)) return true;
    }
    if (depth==HR_MAX_DEPTH) return false;
    for (size_t i=0;i<count && context->commands<HR_MAX_COMMANDS && context->messages;++i)
        if (fields[i].wire==2 && collect_commands(fields[i].bytes,fields[i].size,depth+1,context)) return true;
    return false;
}
static bool classify(const uint8_t *frame, size_t size, int *bpm, int *confidence) {
    if (size<HR_HEADER_SIZE || memcmp(frame,prefix,sizeof(prefix))) return false;
    size_t payload=(size_t)frame[10]|((size_t)frame[11]<<8);
    if (payload!=size-HR_HEADER_SIZE || payload>HR_MAX_PAYLOAD) return false;
    decode_context context={HR_MAX_MESSAGES,0,-1,-1};
    proto_field fields[HR_MAX_FIELDS]; size_t count;
    if (!parse_proto(frame+HR_HEADER_SIZE,payload,fields,&count,&context)) return false;
    uint64_t type=first_varint(fields,count,2);
    if (type!=1 && type!=3) return false;
    for (size_t i=0;i<count && context.commands<HR_MAX_COMMANDS && context.messages;++i) {
        uint32_t n=fields[i].number;
        if (fields[i].wire==2 && (n==5 || n==7 || n==8 || n==9 || n==12) &&
            collect_commands(fields[i].bytes,fields[i].size,0,&context)) {
            *bpm=context.bpm; *confidence=context.confidence; return true;
        }
    }
    return false;
}
static void clear_sample(void) {
    hr.sample_seen=false; hr.stream_was_live=false; hr.bpm=hr.confidence=-1;
}
static void begin_campaign(void) {
    hr.attempts=1; hr.send_failures=0; hr.phase=CONNECT0; hr.due=hr.now;
    hr.stream_was_live=false; hr.state=WARMING;
}
static void stream_frame(uint8_t frame[29], uint8_t sequence, uint8_t service, uint32_t interval) {
    static const uint8_t base[29]={4,0,4,0,0x17,0,0,0,0x10,0,0x11,0,
        8,0,0x10,2,0x42,0x0b,8,0,0x10,2,0x1a,5,1,0,0,0,0};
    memcpy(frame,base,29); frame[13]=sequence&0x7f; frame[19]=service;
    for (unsigned i=0;i<4;++i) frame[25+i]=(uint8_t)(interval>>(8*i));
}
void heart_rate_init(heart_rate_send_fn send) {
    memset(&hr,0,sizeof(hr)); hr.send=send; hr.state=DISABLED; clear_sample();
}
void heart_rate_set_enabled(bool enabled) {
    if (hr.enabled==enabled) return;
    hr.enabled=enabled; hr.used=hr.target=0; hr.send_failures=0; clear_sample();
    if (enabled) {
        if (hr.connected) begin_campaign();
        else {hr.phase=IDLE; hr.state=CONNECTING;}
    } else {
        hr.state=DISABLED;
        hr.phase=hr.connected?STOP84:IDLE;
        hr.due=hr.now;
    }
}
void heart_rate_set_connected(bool connected, uint32_t now) {
    hr.now=now;
    if (hr.connected==connected) return;
    hr.connected=connected; hr.used=hr.target=0; hr.phase=IDLE; hr.send_failures=0;
    clear_sample();
    if (hr.enabled && connected) begin_campaign();
    else hr.state=hr.enabled?CONNECTING:DISABLED;
}
static void advance_phase(hr_phase next, uint32_t delay) {
    hr.phase=next; hr.due=hr.now+delay; hr.send_failures=0;
}
void heart_rate_poll(uint32_t now) {
    hr.now=now;
    if (hr.used && (uint32_t)(now-hr.carry_ms)>2000) hr.used=hr.target=0;
    if (!hr.connected) return;
    if (hr.enabled && hr.stream_was_live && hr.sample_seen) {
        uint32_t age=now-hr.sample_ms;
        if (age>HR_STALE_MS) hr.state=WARMING;
        if (age>=HR_RETRY_MS && hr.phase==IDLE) begin_campaign();
    }
    if (hr.phase==IDLE || !reached(now,hr.due)) return;
    if (hr.phase==WAIT_SAMPLE) {
        if (hr.attempts>=4) {hr.state=UNAVAILABLE; hr.phase=IDLE; return;}
        static const uint32_t backoff[]={500,1000,2000};
        advance_phase(BACKOFF,backoff[hr.attempts-1]); return;
    }
    if (hr.phase==BACKOFF) {
        ++hr.attempts; advance_phase(CONNECT0,0); return;
    }
    uint8_t frame[29]; const uint8_t *packet=frame; uint16_t size=0;
    hr_phase next=IDLE; uint32_t delay=0; bool sequence=false;
    bool stopping=hr.phase>=STOP84;
    switch (hr.phase) {
        case CONNECT0: packet=connect0; size=sizeof(connect0); next=CAPS0; delay=180; break;
        case CAPS0: packet=caps0; size=sizeof(caps0); next=CONNECT4; delay=220; break;
        case CONNECT4: packet=connect4; size=sizeof(connect4); next=CAPS4; delay=180; break;
        case CAPS4: packet=caps4; size=sizeof(caps4); next=ENABLE; delay=220; break;
        case ENABLE: case DISABLE: {
            const uint8_t control[11]={4,0,4,0,9,0,0x30,hr.phase==ENABLE?1u:2u,0,0,0};
            memcpy(frame,control,sizeof(control)); size=sizeof(control);
            next=hr.phase==ENABLE?START84:IDLE; delay=120; break;
        }
        case START84: case START19: case STOP84: case STOP19:
            stream_frame(frame,hr.sequence,(hr.phase==START84 || hr.phase==STOP84)?84:19,stopping?0:1000000);
            size=29; sequence=true;
            if (hr.phase==START84) {next=START19; delay=120;}
            else if (hr.phase==START19) {next=WAIT_SAMPLE; delay=HR_RETRY_MS;}
            else if (hr.phase==STOP84) {next=STOP19; delay=120;}
            else {next=DISABLE; delay=120;}
            break;
        default: return;
    }
    if (!hr.send || !hr.send(packet,size)) {
        if (++hr.send_failures<(stopping?3u:HR_SEND_RETRIES)) {hr.due=now+100; return;}
        if (!stopping) {hr.state=FAILED; hr.phase=IDLE; return;}
        // Shutdown is best effort. A full mic queue must not block later STOPs.
    } else if (sequence) ++hr.sequence;
    advance_phase(next,delay);
}
void heart_rate_receive(const uint8_t *data, size_t size, uint32_t now) {
    hr.now=now;
    if (!data || !size || !hr.enabled || !hr.connected) return;
    if (hr.used && (uint32_t)(now-hr.carry_ms)>2000) hr.used=hr.target=0;
    while (size) {
        if (hr.used<sizeof(prefix)) {
            if (!hr.used) hr.carry_ms=now;
            hr.carry[hr.used++]=*data++; --size;
            while (hr.used && memcmp(hr.carry,prefix,hr.used)) {
                --hr.used; memmove(hr.carry,hr.carry+1,hr.used);
            }
            continue;
        }
        if (hr.used<HR_HEADER_SIZE) {
            hr.carry[hr.used++]=*data++; --size;
            if (hr.used<HR_HEADER_SIZE) continue;
            size_t length=(size_t)hr.carry[10]|((size_t)hr.carry[11]<<8);
            if (length>HR_MAX_PAYLOAD) {hr.used=hr.target=0; continue;}
            hr.target=HR_HEADER_SIZE+length;
        }
        size_t count=hr.target-hr.used;
        if (count>size) count=size;
        memcpy(hr.carry+hr.used,data,count); hr.used+=count; data+=count; size-=count;
        if (hr.used==hr.target) {
            int bpm,confidence;
            if (classify(hr.carry,hr.used,&bpm,&confidence)) {
                hr.bpm=bpm; hr.confidence=confidence; hr.sample_ms=now;
                hr.sample_seen=hr.stream_was_live=true; hr.state=STREAMING;
                hr.phase=IDLE; hr.send_failures=0;
            }
            hr.used=hr.target=0;
        }
    }
}
heart_rate_status heart_rate_get_status(uint32_t now) {
    static const char *const names[]={"disabled","connecting","warming_up","streaming","unavailable","error"};
    heart_rate_status status={hr.enabled,-1,-1,-1,names[hr.state]};
    if (hr.sample_seen && hr.enabled && hr.connected) {
        uint32_t age=now-hr.sample_ms;
        status.age_ms=age>(uint32_t)INT_MAX?INT_MAX:(int)age;
        if (age<=HR_STALE_MS) {status.bpm=hr.bpm; status.confidence=hr.confidence;}
        else if (hr.state==STREAMING) status.state=names[WARMING];
    }
    return status;
}

// Self-test fixtures below are protocol records constructed from the upstream
// Rust decoder schema, not measurements from a person. Real captured ACK/START
// records from LibrePods PR #702 are included as mandatory negative fixtures.
typedef struct {uint8_t bytes[32]; uint16_t size; uint32_t time;} test_packet;
static test_packet test_packets[64];
static unsigned test_count, test_calls;
static bool test_accept;
static bool test_send(const uint8_t *data,uint16_t size) {
    ++test_calls;
    if (!test_accept) return false;
    if (test_count<64 && size<=32) {
        test_packet *p=&test_packets[test_count++]; memcpy(p->bytes,data,size); p->size=size; p->time=hr.now;
    }
    return true;
}
static void test_reset(bool enabled) {
    test_count=test_calls=0; test_accept=true; heart_rate_init(test_send);
    heart_rate_set_connected(true,0); heart_rate_set_enabled(enabled);
}
static size_t test_fixture(uint8_t *data,uint8_t service,uint8_t type,uint8_t bpm,uint8_t confidence,
                           unsigned tail,unsigned command_depth,unsigned payload_depth) {
    uint8_t payload[128]={0},command[256],wrapped[256];
    payload[1]=bpm; payload[2]=confidence; payload[3]=4; memcpy(payload+15,tails[tail%6],3);
    size_t size=18;
    for (unsigned i=0;i<payload_depth;++i) {
        memmove(payload+2,payload,size); payload[0]=0x0a; payload[1]=(uint8_t)size; size+=2;
    }
    command[0]=8; command[1]=service; command[2]=0x1a; command[3]=(uint8_t)size;
    memcpy(command+4,payload,size); size+=4;
    for (unsigned i=0;i<command_depth;++i) {
        wrapped[0]=0x0a; wrapped[1]=(uint8_t)size; memcpy(wrapped+2,command,size);
        size+=2; memcpy(command,wrapped,size);
    }
    memcpy(data,prefix,10); data[10]=(uint8_t)(size+6); data[11]=0;
    data[12]=8; data[13]=1; data[14]=0x10; data[15]=type; data[16]=0x3a; data[17]=(uint8_t)size;
    memcpy(data+18,command,size); return size+18;
}
#define HR_CHECK(c) do { if (!(c)) {fprintf(stderr,"Heart rate self-test failed at line %d: %s\n",__LINE__,#c); heart_rate_init(NULL); return 1;} } while(0)
int heart_rate_self_test(void) {
    uint8_t frame[512],changed[512]; size_t size;
    int bpm,confidence;
    for (unsigned service=0;service<3;++service) for (unsigned tail=0;tail<6;++tail) {
        const uint8_t services[]={19,20,84};
        size=test_fixture(frame,services[service],tail&1?1:3,72,200,tail,tail%4,tail%4);
        HR_CHECK(classify(frame,size,&bpm,&confidence) && bpm==72 && confidence==200);
        for (size_t split=0;split<=size;++split) {
            test_reset(true); heart_rate_receive(frame,split,100); heart_rate_receive(frame+split,size-split,100);
            heart_rate_status s=heart_rate_get_status(100);
            HR_CHECK(s.bpm==72 && s.confidence==200 && !strcmp(s.state,"streaming"));
        }
    }
    // Captured ACK and START: https://github.com/librepods-org/librepods/pull/702#issuecomment-5228447209
    const uint8_t ack[]={4,0,4,0,0x17,0,0,0,0x10,0,8,0,8,0x0b,0x10,1,0x4a,2,8,0x13};
    const uint8_t start[]={4,0,4,0,0x17,0,0,0,0x10,0,0x10,0,8,0x87,1,0x42,0x0b,8,0x13,0x10,2,0x1a,5,1,0x40,0x42,0x0f,0};
    HR_CHECK(!classify(ack,sizeof(ack),&bpm,&confidence));
    HR_CHECK(!classify(start,sizeof(start),&bpm,&confidence));
    size=test_fixture(frame,20,1,72,200,0,0,0);
    for (size_t n=0;n<size;++n) HR_CHECK(!classify(frame,n,&bpm,&confidence));
    memcpy(changed,frame,size); changed[15]=2; HR_CHECK(!classify(changed,size,&bpm,&confidence));
    memcpy(changed,frame,size); changed[19]=14; HR_CHECK(!classify(changed,size,&bpm,&confidence));
    memcpy(changed,frame,size); changed[23]=29; HR_CHECK(!classify(changed,size,&bpm,&confidence));
    memcpy(changed,frame,size); changed[23]=221; HR_CHECK(!classify(changed,size,&bpm,&confidence));
    memcpy(changed,frame,size); changed[24]=127; HR_CHECK(!classify(changed,size,&bpm,&confidence));
    memcpy(changed,frame,size); changed[size-1]=0x81; HR_CHECK(!classify(changed,size,&bpm,&confidence));
    memcpy(changed,frame,size); changed[size]=0x80; changed[10]++; HR_CHECK(!classify(changed,size+1,&bpm,&confidence));
    // Overflowing varints and excessive nesting must fail closed.
    memset(changed,0xff,sizeof(changed)); memcpy(changed,prefix,10); changed[10]=20; changed[11]=0;
    HR_CHECK(!classify(changed,32,&bpm,&confidence));
    size_t deep=test_fixture(changed,20,1,72,200,0,4,0); HR_CHECK(!classify(changed,deep,&bpm,&confidence));
    deep=test_fixture(changed,20,1,72,200,0,0,4); HR_CHECK(!classify(changed,deep,&bpm,&confidence));
    // A malformed length must not poison following complete frames.
    test_reset(true); memcpy(changed,prefix,10); changed[10]=0xff; changed[11]=0xff;
    heart_rate_receive(changed,12,0); heart_rate_receive(frame,size,1); HR_CHECK(heart_rate_get_status(1).bpm==72);
    test_reset(true); heart_rate_receive(frame,15,0); heart_rate_poll(2001); heart_rate_receive(frame,size,2002);
    HR_CHECK(heart_rate_get_status(2002).bpm==72);
    // Deterministic arbitrary input: bounded memory, no crashes, then recovery.
    test_reset(true); uint32_t random=0x12345678;
    for (unsigned iteration=0;iteration<5000;++iteration) {
        for (unsigned i=0;i<sizeof(changed);++i) {random=random*1664525u+1013904223u; changed[i]=(uint8_t)(random>>24);}
        heart_rate_receive(changed,(random%sizeof(changed))+1,iteration);
        HR_CHECK(hr.used<=sizeof(hr.carry));
    }
    heart_rate_poll(8000); heart_rate_receive(frame,size,8001); HR_CHECK(heart_rate_get_status(8001).bpm==72);
    // Exact sequence, payload, delays, and no busy retry loop on a full queue.
    test_reset(true);
    const uint32_t times[]={0,180,400,580,800,920,1040};
    for (unsigned i=0;i<7;++i) {heart_rate_poll(times[i]); HR_CHECK(test_count==i+1);}
    HR_CHECK(test_packets[0].size==16 && !memcmp(test_packets[0].bytes,connect0,16));
    HR_CHECK(test_packets[4].size==11 && test_packets[4].bytes[6]==0x30 && test_packets[4].bytes[7]==1);
    uint8_t expected[29]; stream_frame(expected,0,84,1000000);
    HR_CHECK(test_packets[5].size==29 && !memcmp(test_packets[5].bytes,expected,29));
    stream_frame(expected,1,19,1000000); HR_CHECK(!memcmp(test_packets[6].bytes,expected,29));
    heart_rate_receive(frame,size,7000); HR_CHECK(heart_rate_get_status(12000).bpm==72);
    HR_CHECK(heart_rate_get_status(12001).bpm==-1);
    heart_rate_poll(19000); HR_CHECK(test_count==8 && !strcmp(heart_rate_get_status(19000).state,"warming_up"));
    heart_rate_set_enabled(false); heart_rate_poll(19000); heart_rate_poll(19120); heart_rate_poll(19240);
    HR_CHECK(test_packets[test_count-3].bytes[19]==84 && test_packets[test_count-3].bytes[25]==0);
    HR_CHECK(test_packets[test_count-2].bytes[19]==19 && test_packets[test_count-2].bytes[25]==0);
    HR_CHECK(test_packets[test_count-1].bytes[6]==0x30 && test_packets[test_count-1].bytes[7]==2);
    HR_CHECK(!heart_rate_get_status(19240).enabled && heart_rate_get_status(19240).bpm==-1);
    heart_rate_receive(frame,size,19241); HR_CHECK(heart_rate_get_status(19241).bpm==-1);
    test_reset(true); test_accept=false;
    for (uint32_t now=0;now<=2000;++now) heart_rate_poll(now);
    HR_CHECK(test_calls==HR_SEND_RETRIES && !strcmp(heart_rate_get_status(2000).state,"error"));
    heart_rate_set_enabled(false);
    for (uint32_t now=2000;now<=4000;++now) heart_rate_poll(now);
    HR_CHECK(test_calls==HR_SEND_RETRIES+9 && !strcmp(heart_rate_get_status(4000).state,"disabled"));
    test_reset(true);
    for (uint32_t now=0;now<=70000;now+=20) heart_rate_poll(now);
    HR_CHECK(hr.attempts==4 && test_count==28 && !strcmp(heart_rate_get_status(70000).state,"unavailable"));
    heart_rate_set_connected(false,70001); HR_CHECK(!strcmp(heart_rate_get_status(70001).state,"connecting"));
    heart_rate_set_connected(true,70002); heart_rate_poll(70002); HR_CHECK(test_count==29);
    // Unsigned monotonic time wraps without expiring a fresh sample early.
    heart_rate_receive(frame,size,UINT32_MAX-100); HR_CHECK(heart_rate_get_status(100).age_ms==201);
    heart_rate_init(NULL);
    puts("Heart rate: bounded RTBuddy parser, captured negative fixtures, split/fuzz and lifecycle tests PASS");
    return 0;
}
