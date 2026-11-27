// SPDX-License-Identifier: GPL-3.0-only
#ifndef NTPODS_DIAGNOSTIC_QUEUE_H
#define NTPODS_DIAGNOSTIC_QUEUE_H
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#define NTPODS_DIAGNOSTIC_SLOTS 32
#define NTPODS_DIAGNOSTIC_LINE 512
typedef struct {
    char lines[NTPODS_DIAGNOSTIC_SLOTS][NTPODS_DIAGNOSTIC_LINE];
    unsigned head,count;
    uint32_t drops;
} diagnostic_queue;
// Called under the external-control lock. A stalled log consumer cannot steal
// packet slots or turn diagnostic loss into a Bluetooth control-queue failure.
static bool diagnostic_queue_push(diagnostic_queue *q,const char *line) {
    size_t length=strlen(line);
    if(length>=NTPODS_DIAGNOSTIC_LINE||q->count==NTPODS_DIAGNOSTIC_SLOTS){q->drops++;return false;}
    memcpy(q->lines[(q->head+q->count)%NTPODS_DIAGNOSTIC_SLOTS],line,length+1);q->count++;return true;
}
static bool diagnostic_queue_pop(diagnostic_queue *q,char *line) {
    if(!q->count)return false;
    strcpy(line,q->lines[q->head]);q->head=(q->head+1)%NTPODS_DIAGNOSTIC_SLOTS;q->count--;return true;
}
static bool diagnostic_json(const char *message,char *line,size_t capacity) {
    const char *prefix="@NTPODS {\"event\":\"diagnostic\",\"message\":\"";
    size_t used=strlen(prefix);
    if(capacity<used+4)return false;
    memcpy(line,prefix,used);
    for(const unsigned char *p=(const unsigned char *)message;*p;p++) {
        unsigned char ch=*p;
        if(ch<32)ch=' '; // one bounded line, even when a diagnostic includes CR/LF
        size_t needed=(ch=='"'||ch=='\\')?2:1;
        if(used+needed+4>capacity)return false;
        if(needed==2)line[used++]='\\';
        line[used++]=(char)ch;
    }
    memcpy(line+used,"\"}\n",4);return true;
}
#endif
