// SPDX-License-Identifier: GPL-3.0-only
// Bounded control-only forwarding. Bluetooth audio never enters this queue.
// Pipe backpressure belongs to this writer thread, not the BTstack audio loop.
#include <Windows.h>
#include <stdio.h>
#include <string.h>
#include <io.h>
#include <stdarg.h>
#include "external_control.h"
#include "ntpods_protocol.h"
#include "diagnostic_queue.h"
#include "serial_config.h"
#define PACKET_SLOTS 128
typedef struct { uint8_t data[NTPODS_CONTROL_MAX]; uint16_t size; bool att, text; } packet;
static packet queue[PACKET_SLOTS];
static unsigned head, count;
static diagnostic_queue diagnostics;
static CRITICAL_SECTION lock;
static HANDLE wake, writer;
static volatile LONG stopping, drops;
static bool enabled;
static FILE *protocol_output;
FILE *external_control_output(void) { return protocol_output ? protocol_output : stdout; }
static DWORD WINAPI write_packets(void *context) {
    (void)context;
    packet next;
    char hex[NTPODS_CONTROL_MAX*2+1];
    char diagnostic[NTPODS_DIAGNOSTIC_LINE];
    const char digits[]="0123456789abcdef";
    while (!InterlockedCompareExchange(&stopping,0,0)) {
        WaitForSingleObject(wake,1000);
        for (;;) {
            EnterCriticalSection(&lock);
            bool available=count!=0;
            if (available) { next=queue[head]; head=(head+1)%PACKET_SLOTS; --count; }
            bool have_diagnostic=!available&&diagnostic_queue_pop(&diagnostics,diagnostic);
            LeaveCriticalSection(&lock);
            if (InterlockedCompareExchange(&stopping,0,0)) break;
            if(have_diagnostic){fputs(diagnostic,external_control_output());continue;}
            if (!available) break;
            if (next.text) { fwrite(next.data,1,next.size,external_control_output()); continue; }
            for (unsigned i=0;i<next.size;i++) { hex[2*i]=digits[next.data[i]>>4]; hex[2*i+1]=digits[next.data[i]&15]; }
            hex[next.size*2]=0;
            fprintf(external_control_output(),"@NTPODS {\"event\":\"packet\",\"channel\":\"%s\",\"data\":\"%s\"}\n",next.att?"att":"aacp",hex);
        }
    }
    return 0;
}
bool external_control_start(bool requested) {
    if (!requested) return true;
    // Keep machine-readable output separate from BTstack's multi-call printf
    // diagnostics. Otherwise a packet can land halfway through an inquiry log.
    int descriptor=_dup(_fileno(stdout));
    if (descriptor<0) { serial_startup_error("control","DuplicateStdout",0);return false; }
    protocol_output=_fdopen(descriptor,"wb");
    if (!protocol_output) { serial_startup_error("control","OpenProtocolOutput",0);_close(descriptor); return false; }
    setvbuf(protocol_output,NULL,_IONBF,0);
    if (!freopen("NUL","w",stdout)) { serial_startup_error("control","RedirectStdout",0);fclose(protocol_output);protocol_output=NULL;return false; }
    InitializeCriticalSection(&lock);
    wake=CreateEventW(NULL,FALSE,FALSE,NULL);
    if (!wake) serial_startup_error("control","CreateOutputEvent",GetLastError());
    else {
        writer=CreateThread(NULL,0,write_packets,NULL,0,NULL);
        if (!writer) serial_startup_error("control","CreateOutputThread",GetLastError());
    }
    if (!writer) { if (wake) CloseHandle(wake); DeleteCriticalSection(&lock); fclose(protocol_output);protocol_output=NULL;return false; }
    enabled=true;
    return true;
}
bool external_control_enabled(void) { return enabled; }
void external_control_packet(bool att,const uint8_t *data,uint16_t size) {
    if (!enabled || !size || !data) return;
    EnterCriticalSection(&lock);
    if (size>NTPODS_CONTROL_MAX || count==PACKET_SLOTS) InterlockedIncrement(&drops);
    else {
        packet *p=&queue[(head+count)%PACKET_SLOTS];
        memcpy(p->data,data,size); p->size=size; p->att=att; p->text=false; ++count;
        SetEvent(wake);
    }
    LeaveCriticalSection(&lock);
}
void external_control_printf(const char *format, ...) {
    va_list args;va_start(args,format);
    if (!enabled) { vprintf(format,args);va_end(args);return; }
    char line[NTPODS_CONTROL_MAX];
    int length=vsnprintf(line,sizeof(line),format,args);va_end(args);
    if (length<=0 || length>=(int)sizeof(line)) { InterlockedIncrement(&drops);return; }
    EnterCriticalSection(&lock);
    if (count==PACKET_SLOTS) InterlockedIncrement(&drops);
    else { packet *p=&queue[(head+count)%PACKET_SLOTS];memcpy(p->data,line,length);p->size=(uint16_t)length;p->text=true;++count;SetEvent(wake); }
    LeaveCriticalSection(&lock);
}
uint32_t external_control_drops(void) { return (uint32_t)InterlockedCompareExchange(&drops,0,0); }
void external_control_diagnostic(const char *format, ...) {
    // The standalone panel already receives its existing stdout diagnostics.
    if(!enabled)return;
    char message[448],line[NTPODS_DIAGNOSTIC_LINE];
    va_list args;va_start(args,format);int length=vsnprintf(message,sizeof(message),format,args);va_end(args);
    bool valid=length>0&&length<(int)sizeof(message)&&diagnostic_json(message,line,sizeof(line));
    EnterCriticalSection(&lock);
    if(valid){if(diagnostic_queue_push(&diagnostics,line))SetEvent(wake);}
    else diagnostics.drops++;
    LeaveCriticalSection(&lock);
}
uint32_t external_control_diagnostic_drops(void) {
    if(!enabled)return 0;
    EnterCriticalSection(&lock);uint32_t value=diagnostics.drops;LeaveCriticalSection(&lock);return value;
}
void external_control_stop(void) {
    if (!enabled) return;
    enabled=false;
    InterlockedExchange(&stopping,1); SetEvent(wake);
    CancelSynchronousIo(writer);
    // Cancellation releases a blocked WriteFile. Do not free queue synchronization
    // until the writer is gone; OS teardown owns it if the pipe is unresponsive.
    if (WaitForSingleObject(writer,2000)==WAIT_OBJECT_0) { CloseHandle(writer); CloseHandle(wake); DeleteCriticalSection(&lock); }
}
