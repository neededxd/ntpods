// SPDX-License-Identifier: GPL-3.0-only
#include "audio_bridge.h"
#include <Windows.h>
#include <stdio.h>
#include <string.h>
#include <assert.h>
#include "serial_config.h"

#define QUEUE_CAPACITY 128
typedef struct {
 bridge_frame frames[QUEUE_CAPACITY];
 uint64_t arrival_qpc[QUEUE_CAPACITY];
 unsigned head,count;
 uint32_t playback_frames,playback_high_water_frames;
} frame_queue;
typedef struct {uint8_t data[NTPODS_FRAME_MAX+12]; unsigned used;} frame_parser;
static HANDLE serial=INVALID_HANDLE_VALUE, reader, writer, output_event;
static CRITICAL_SECTION lock;
static volatile LONG running;
static frame_queue rx,tx;
static uint32_t next_sequence;
static bool initialized;
static audio_bridge_playback_stats_t playback_stats;
static uint32_t open_generation,last_received_sequence;
static bool have_received_sequence;
static uint32_t playback_frames_in(const bridge_frame *f){return f->type==1?f->size/4:0;}
static void queue_push_timed(frame_queue *q,const bridge_frame *f,uint64_t arrival){
 if(q->count==QUEUE_CAPACITY){
  q->playback_frames-=playback_frames_in(&q->frames[q->head]);
  q->head=(q->head+1)%QUEUE_CAPACITY;q->count--;
 }
 unsigned tail=(q->head+q->count)%QUEUE_CAPACITY;
 q->frames[tail]=*f;q->arrival_qpc[tail]=arrival;q->count++;
 q->playback_frames+=playback_frames_in(f);
 if(q->playback_frames>q->playback_high_water_frames)q->playback_high_water_frames=q->playback_frames;
}
static void queue_push(frame_queue *q,const bridge_frame *f){queue_push_timed(q,f,0);}
static bool queue_pop(frame_queue *q,bridge_frame *f){
 if(!q->count)return false;
 *f=q->frames[q->head];q->playback_frames-=playback_frames_in(f);
 q->head=(q->head+1)%QUEUE_CAPACITY;q->count--;return true;
}
static uint64_t qpc_now(void){LARGE_INTEGER counter={0};QueryPerformanceCounter(&counter);return (uint64_t)counter.QuadPart;}
static uint16_t read16(const uint8_t *p){return (uint16_t)(p[0]|p[1]<<8);}
static uint32_t read32(const uint8_t *p){return (uint32_t)p[0]|(uint32_t)p[1]<<8|(uint32_t)p[2]<<16|(uint32_t)p[3]<<24;}
static void write32(uint8_t *p,uint32_t v){for(int i=0;i<4;i++)p[i]=(uint8_t)(v>>(i*8));}
static void parser_feed(frame_parser *p,const uint8_t *data,unsigned count,void(*received)(const bridge_frame *)){
 for(unsigned i=0;i<count;i++){
  if(p->used==sizeof(p->data)){memmove(p->data,p->data+1,--p->used);}
  p->data[p->used++]=data[i];
  while(p->used>=4 && memcmp(p->data,"NTPD",4)){memmove(p->data,p->data+1,--p->used);}
  if(p->used<12)continue;
  uint16_t length=read16(p->data+6);
  if(length>NTPODS_FRAME_MAX){memmove(p->data,p->data+1,--p->used);continue;}
  if(p->used!=12u+length)continue;
  bridge_frame frame;frame.type=p->data[4];frame.flags=p->data[5];frame.size=length;frame.sequence=read32(p->data+8);memcpy(frame.data,p->data+12,length);p->used=0;received(&frame);
 }
}
static bool valid_received_frame(const bridge_frame *f){
 if(f->flags)return false;
 return (f->type==1 && f->size && !(f->size%4))
     || (f->type==3 && f->size==4 && read16(f->data+2)==1)
     || (f->type==8 && f->size==8 && f->data[0]==1 && f->data[1]<=1 && f->data[2]==1 && !f->data[3])
     || (f->type==6 && f->size>=16 && f->size<=64 && !(f->size%4));
}
// Called under lock. Keep arrivals separate from queue retention: frames later
// evicted or intentionally discarded must still count toward input clock rate.
static void receive_frame_at(const bridge_frame *f,uint64_t arrival){
 if(have_received_sequence){
  uint32_t step=f->sequence-last_received_sequence;
  if(step!=1){
   playback_stats.sequence_gap_events++;
   if(step>1 && step<0x80000000u)playback_stats.missing_packets+=step-1;
  }
 }
 have_received_sequence=true;last_received_sequence=f->sequence;
 if(rx.count==QUEUE_CAPACITY){
  playback_stats.rx_evictions++;
  playback_stats.playback_evicted_frames+=playback_frames_in(&rx.frames[rx.head]);
 }
 uint32_t frames=playback_frames_in(f);
 if(frames){playback_stats.received_frames+=frames;playback_stats.received_qpc=arrival;}
 queue_push_timed(&rx,f,arrival);
}
static void receive_frame(const bridge_frame *f){
 if(!valid_received_frame(f))return;
 uint64_t arrival=qpc_now();
 EnterCriticalSection(&lock);receive_frame_at(f,arrival);LeaveCriticalSection(&lock);
}
// Read and write MUST be overlapped on this shared COM handle. Synchronous
// handles serialize operations, allowing mic writes to starve USB playback.
// Each worker owns its event, OVERLAPPED and buffers until I/O completes.
static bool transfer(bool writing, void *buffer, DWORD length, DWORD *transferred, OVERLAPPED *operation){
 ResetEvent(operation->hEvent);
 BOOL ok = writing ? WriteFile(serial,buffer,length,transferred,operation)
                   : ReadFile(serial,buffer,length,transferred,operation);
 if(ok)return true;
 if(GetLastError()!=ERROR_IO_PENDING)return false;
 if(!InterlockedCompareExchange(&running,0,0))CancelIoEx(serial,operation);
 return GetOverlappedResult(serial,operation,transferred,TRUE)!=FALSE;
}
static DWORD WINAPI reader_thread(void *arg){
 (void)arg;frame_parser parser={0};uint8_t buffer[8192];OVERLAPPED operation={0};
 operation.hEvent=CreateEvent(NULL,TRUE,FALSE,NULL);
 if(!operation.hEvent){serial_startup_error("pcm","CreateReadEvent",GetLastError());goto done;}
 while(InterlockedCompareExchange(&running,0,0)){
  DWORD got=0;
  if(!transfer(false,buffer,sizeof(buffer),&got,&operation)){
   if(InterlockedCompareExchange(&running,0,0))fprintf(stderr,"Audio bridge read failed: %lu\n",GetLastError());
   break;
  }
  if(got)parser_feed(&parser,buffer,got,receive_frame);
 }
 CloseHandle(operation.hEvent);
done:
 InterlockedExchange(&running,0);SetEvent(output_event);return 0;
}
static DWORD WINAPI writer_thread(void *arg){
 (void)arg;bridge_frame f;uint8_t buffer[NTPODS_FRAME_MAX+12];OVERLAPPED operation={0};
 operation.hEvent=CreateEvent(NULL,TRUE,FALSE,NULL);
 if(!operation.hEvent){serial_startup_error("pcm","CreateWriteEvent",GetLastError());InterlockedExchange(&running,0);return 0;}
 while(InterlockedCompareExchange(&running,0,0)){
  bool found;EnterCriticalSection(&lock);found=queue_pop(&tx,&f);LeaveCriticalSection(&lock);
  if(!found){WaitForSingleObject(output_event,100);continue;}
  memcpy(buffer,"NTPD",4);buffer[4]=f.type;buffer[5]=0;buffer[6]=(uint8_t)f.size;buffer[7]=(uint8_t)(f.size>>8);write32(buffer+8,f.sequence);memcpy(buffer+12,f.data,f.size);
  DWORD offset=0,total=(DWORD)f.size+12;
  while(offset<total && InterlockedCompareExchange(&running,0,0)){
   DWORD sent=0;
   if(!transfer(true,buffer+offset,total-offset,&sent,&operation)||!sent){
    if(InterlockedCompareExchange(&running,0,0))fprintf(stderr,"Audio bridge write failed: %lu\n",GetLastError());
    InterlockedExchange(&running,0);break;
   }
   offset+=sent;
  }
 }
 CloseHandle(operation.hEvent);return 0;
}
bool audio_bridge_open(const char *port){
 char path[64];snprintf(path,sizeof(path),"\\\\.\\%s",port);
 serial=CreateFileA(path,GENERIC_READ|GENERIC_WRITE,0,NULL,OPEN_EXISTING,FILE_FLAG_OVERLAPPED,NULL);
 if(serial==INVALID_HANDLE_VALUE){serial_startup_error("pcm","CreateFile",GetLastError());return false;}
 DCB dcb={0};dcb.DCBlength=sizeof(dcb);
 if(!GetCommState(serial,&dcb)){serial_startup_error("pcm","GetCommState",GetLastError());goto fail;}
 serial_binary_configure(&dcb,3000000,false);
 if(!SetCommState(serial,&dcb)){serial_startup_error("pcm","SetCommState",GetLastError());goto fail;}
 COMMTIMEOUTS timeouts={MAXDWORD,0,20,0,500};
 if(!SetCommTimeouts(serial,&timeouts)){serial_startup_error("pcm","SetCommTimeouts",GetLastError());goto fail;}
 if(!SetupComm(serial,65536,65536)){serial_startup_error("pcm","SetupComm",GetLastError());goto fail;}
 // Match the HCI port's explicit clean-session edge. Firmware clears partial
 // NTPD frames, gain ownership and audio buffers only when DTR really changes.
 if(!EscapeCommFunction(serial,CLRDTR)){serial_startup_error("pcm","ClearDTR",GetLastError());goto fail;}
 Sleep(30);
 if(!EscapeCommFunction(serial,SETDTR)){serial_startup_error("pcm","SetDTR",GetLastError());goto fail;}
 if(!PurgeComm(serial,PURGE_RXCLEAR|PURGE_TXCLEAR)){serial_startup_error("pcm","PurgeComm",GetLastError());goto fail;}
 InitializeCriticalSection(&lock);initialized=true;output_event=CreateEvent(NULL,FALSE,FALSE,NULL);
 if(!output_event){serial_startup_error("pcm","CreateOutputEvent",GetLastError());goto fail;}
 memset(&rx,0,sizeof(rx));memset(&tx,0,sizeof(tx));next_sequence=0;
 LARGE_INTEGER frequency;
 if(!QueryPerformanceFrequency(&frequency) || frequency.QuadPart<=0){serial_startup_error("pcm","QueryPerformanceFrequency",0);goto fail;}
 memset(&playback_stats,0,sizeof(playback_stats));
 playback_stats.qpc_frequency=(uint64_t)frequency.QuadPart;
 playback_stats.generation=++open_generation;
 have_received_sequence=false;last_received_sequence=0;InterlockedExchange(&running,1);
 reader=CreateThread(NULL,0,reader_thread,NULL,0,NULL);
 if(!reader){serial_startup_error("pcm","CreateReaderThread",GetLastError());goto fail;}
 writer=CreateThread(NULL,0,writer_thread,NULL,0,NULL);
 if(!writer){serial_startup_error("pcm","CreateWriterThread",GetLastError());goto fail;}
 audio_bridge_send(4,NULL,0);return true;
 fail:audio_bridge_close();return false;
}
void audio_bridge_close(void){
 InterlockedExchange(&running,0);
 if(output_event)SetEvent(output_event);
 if(serial!=INVALID_HANDLE_VALUE)CancelIoEx(serial,NULL);
 // Workers wait for cancellation completion before releasing their own events
 // and stack buffers. Join before closing the serial handle or queue lock.
 if(reader){WaitForSingleObject(reader,INFINITE);CloseHandle(reader);reader=NULL;}
 if(writer){WaitForSingleObject(writer,INFINITE);CloseHandle(writer);writer=NULL;}
 if(serial!=INVALID_HANDLE_VALUE){EscapeCommFunction(serial,CLRDTR);CloseHandle(serial);serial=INVALID_HANDLE_VALUE;}
 if(output_event){CloseHandle(output_event);output_event=NULL;}
 if(initialized){DeleteCriticalSection(&lock);initialized=false;}
}
bool audio_bridge_pop(bridge_frame *f){if(!initialized)return false;EnterCriticalSection(&lock);bool ok=queue_pop(&rx,f);LeaveCriticalSection(&lock);return ok;}
bool audio_bridge_send(uint8_t type,const void *data,uint16_t size){if(!initialized||size>NTPODS_FRAME_MAX||!audio_bridge_alive())return false;bridge_frame f;f.type=type;f.flags=0;f.size=size;if(size)memcpy(f.data,data,size);EnterCriticalSection(&lock);f.sequence=next_sequence++;queue_push(&tx,&f);LeaveCriticalSection(&lock);SetEvent(output_event);return true;}
bool audio_bridge_alive(void){return InterlockedCompareExchange(&running,0,0)!=0;}
// Keep queued profile controls when discarding microphone PCM.
static void queue_drop_type(frame_queue *q,uint8_t type){
 unsigned keep=0,count=q->count;
 q->playback_frames=0;
 for(unsigned i=0;i<count;i++){
  unsigned from=(q->head+i)%QUEUE_CAPACITY;
  if(q->frames[from].type!=type){
   unsigned to=(q->head+keep++)%QUEUE_CAPACITY;
   if(to!=from){q->frames[to]=q->frames[from];q->arrival_qpc[to]=q->arrival_qpc[from];}
   q->playback_frames+=playback_frames_in(&q->frames[to]);
  }
 }
 q->count=keep;
}
void audio_bridge_reset_mic(void){if(!initialized)return;EnterCriticalSection(&lock);queue_drop_type(&tx,2);LeaveCriticalSection(&lock);}
static uint32_t queue_discard_playback(frame_queue *q){
 uint32_t samples=0;
 for(unsigned i=0;i<q->count;i++){
  const bridge_frame *frame=&q->frames[(q->head+i)%QUEUE_CAPACITY];
  if(frame->type==1)samples+=frame->size/4;
 }
 queue_drop_type(q,1);
 return samples;
}
uint32_t audio_bridge_discard_playback(void){
 if(!initialized)return 0;
 EnterCriticalSection(&lock);
 uint32_t samples=queue_discard_playback(&rx);
 playback_stats.playback_discarded_frames+=samples;
 LeaveCriticalSection(&lock);
 return samples;
}
// Called under lock. Arrival ages reflect the oldest queued PCM, not an older
// control/status message; snapshot observation time never changes arrival time.
static void playback_snapshot_at(audio_bridge_playback_stats_t *stats,uint64_t now){
 *stats=playback_stats;
 stats->now_qpc=now;stats->queued_frames=rx.playback_frames;
 stats->queued_high_water_frames=rx.playback_high_water_frames;
 stats->oldest_queued_age_ms=0;
 for(unsigned i=0;i<rx.count;i++){
  unsigned index=(rx.head+i)%QUEUE_CAPACITY;
  if(!playback_frames_in(&rx.frames[index]))continue;
  if(stats->qpc_frequency && now>=rx.arrival_qpc[index]){
   double age=(double)(now-rx.arrival_qpc[index])*1000.0/(double)stats->qpc_frequency;
   stats->oldest_queued_age_ms=age>=UINT32_MAX?UINT32_MAX:(uint32_t)age;
  }
  break;
 }
}
bool audio_bridge_get_playback_stats(audio_bridge_playback_stats_t *stats){
 if(!stats)return false;
 memset(stats,0,sizeof(*stats));
 if(!initialized)return false;
 EnterCriticalSection(&lock);playback_snapshot_at(stats,qpc_now());LeaveCriticalSection(&lock);
 return true;
}
static unsigned test_frames;
static void test_receive(const bridge_frame *f){assert(f->type==3);assert(f->size==4);assert(f->data[2]==1);test_frames++;}
static void playback_stats_self_test(void){
 audio_bridge_playback_stats_t stats;
 bridge_frame f={0},out;
 // No serial port or worker is opened by these tests.
 assert(!initialized);
 memset(&stats,0xff,sizeof(stats));
 assert(!audio_bridge_get_playback_stats(&stats) && !stats.received_frames && !stats.qpc_frequency);
 assert(!audio_bridge_get_playback_stats(NULL));
 InitializeCriticalSection(&lock);initialized=true;
 memset(&rx,0,sizeof(rx));memset(&playback_stats,0,sizeof(playback_stats));
 playback_stats.qpc_frequency=1000;playback_stats.generation=7;
 have_received_sequence=false;
 assert(audio_bridge_get_playback_stats(&stats) && stats.generation==7 && !stats.received_qpc && !stats.oldest_queued_age_ms);
 // Global wire sequence includes controls and wraps normally. Reader counters
 // and timestamps stay fixed while the consumer snapshots or drains old data.
 f.type=3;f.size=4;f.sequence=UINT32_MAX-1;receive_frame_at(&f,100);
 f.type=1;f.size=192;f.sequence=UINT32_MAX;receive_frame_at(&f,200);
 f.type=3;f.size=4;f.sequence=0;receive_frame_at(&f,250);
 playback_snapshot_at(&stats,300);
 assert(stats.received_frames==48 && stats.received_qpc==200 && stats.queued_frames==48);
 assert(stats.queued_high_water_frames==48 && stats.oldest_queued_age_ms==100 && !stats.sequence_gap_events);
 f.type=1;f.size=384;f.sequence=2;receive_frame_at(&f,400);
 f.type=3;f.size=4;receive_frame_at(&f,450); // duplicate sequence
 f.sequence=1;receive_frame_at(&f,460); // backward sequence, not a huge missing count
 playback_snapshot_at(&stats,500);
 assert(stats.received_frames==144 && stats.received_qpc==400 && stats.queued_frames==144);
 assert(stats.sequence_gap_events==3 && stats.missing_packets==1);
 assert(audio_bridge_pop(&out) && out.sequence==UINT32_MAX-1);
 assert(audio_bridge_pop(&out) && out.sequence==UINT32_MAX);
 playback_snapshot_at(&stats,900);
 assert(stats.received_frames==144 && stats.received_qpc==400 && stats.now_qpc==900);
 assert(stats.queued_frames==96 && stats.queued_high_water_frames==144 && stats.oldest_queued_age_ms==500);
 assert(audio_bridge_discard_playback()==96);
 playback_snapshot_at(&stats,1000);
 assert(stats.playback_discarded_frames==96 && stats.received_frames==144 && !stats.queued_frames && !stats.oldest_queued_age_ms);
 assert(audio_bridge_pop(&out) && out.sequence==0 && out.type==3);
 assert(audio_bridge_pop(&out) && out.sequence==2 && out.type==3);
 assert(audio_bridge_pop(&out) && out.sequence==1 && out.type==3);
 assert(!audio_bridge_pop(&out));
 // Overflow telemetry counts every evicted RX packet but attributes PCM loss
 // only to evicted playback. A control eviction must not look like audio loss.
 memset(&rx,0,sizeof(rx));memset(&playback_stats,0,sizeof(playback_stats));
 playback_stats.qpc_frequency=1000;have_received_sequence=false;
 for(unsigned i=0;i<QUEUE_CAPACITY;i++){
  f.type=(i%2)?3:1;f.size=(i%2)?4:192;f.sequence=i;receive_frame_at(&f,1000+i);
 }
 f.type=3;f.size=4;f.sequence=128;receive_frame_at(&f,1200);
 f.type=1;f.size=384;f.sequence=129;receive_frame_at(&f,1300);
 playback_snapshot_at(&stats,2000);
 assert(stats.rx_evictions==2 && stats.playback_evicted_frames==48 && !stats.sequence_gap_events);
 assert(stats.received_frames==3168 && stats.received_qpc==1300);
 assert(stats.queued_frames==3120 && stats.queued_high_water_frames==3120 && stats.oldest_queued_age_ms==998);
 queue_drop_type(&rx,3); // compaction preserves arrival timestamps after wrap
 playback_snapshot_at(&stats,2000);
 assert(stats.queued_frames==3120 && stats.oldest_queued_age_ms==998 && rx.count==64);
 assert(audio_bridge_pop(&out) && out.sequence==2);
 playback_snapshot_at(&stats,2000);
 assert(stats.queued_frames==3072 && stats.oldest_queued_age_ms==996);
 assert(audio_bridge_discard_playback()==3072 && !rx.playback_frames);
 f.type=1;f.size=4;f.sequence=130;receive_frame_at(&f,1);
 playback_snapshot_at(&stats,0);assert(!stats.oldest_queued_age_ms);
 playback_stats.qpc_frequency=1;
 playback_snapshot_at(&stats,UINT64_MAX);assert(stats.oldest_queued_age_ms==UINT32_MAX);
 DeleteCriticalSection(&lock);initialized=false;
 memset(&rx,0,sizeof(rx));memset(&playback_stats,0,sizeof(playback_stats));
 have_received_sequence=false;last_received_sequence=0;
}
int audio_bridge_self_test(void){
 uint8_t valid[]={ 'N','T','P','D',3,0,4,0,7,0,0,0,1,1,1,0};frame_parser p={0};test_frames=0;
 for(unsigned split=0;split<=sizeof(valid);split++){p.used=0;parser_feed(&p,valid,split,test_receive);parser_feed(&p,valid+split,sizeof(valid)-split,test_receive);}assert(test_frames==sizeof(valid)+1);
 uint8_t bad[]={0xFF,0x00,'N','T','P','D',1,0,0xFF,0xFF,0,0,0,0};p.used=0;parser_feed(&p,bad,sizeof(bad),test_receive);parser_feed(&p,valid,sizeof(valid),test_receive);assert(test_frames==sizeof(valid)+2);
 frame_queue q={0};bridge_frame f={0};for(unsigned i=0;i<QUEUE_CAPACITY+3;i++){f.sequence=i;queue_push(&q,&f);}assert(q.count==QUEUE_CAPACITY);assert(queue_pop(&q,&f)&&f.sequence==3);
 // Filtering a wrapped queue preserves profile controls and status order.
 memset(&q,0,sizeof(q));q.head=QUEUE_CAPACITY-2;
 for(unsigned i=0;i<6;i++){f.type=(i%2)?7:2;f.sequence=i;queue_push(&q,&f);}
 queue_drop_type(&q,2);assert(q.count==3);
 for(unsigned i=1;i<6;i+=2)assert(queue_pop(&q,&f)&&f.type==7&&f.sequence==i);
 // A START boundary discards only old playback. State and gain acknowledgements
 // stay in order, including when the producer queue wraps around.
 memset(&q,0,sizeof(q));q.head=QUEUE_CAPACITY-3;
 for(unsigned i=0;i<8;i++){f.type=(i%2)?(i%4==1?3:8):1;f.size=(i%2)?4:192;f.sequence=i;queue_push(&q,&f);}
 assert(queue_discard_playback(&q)==192 && q.count==4);
 assert(queue_discard_playback(&q)==0 && q.count==4);
 for(unsigned i=1;i<8;i+=2)assert(queue_pop(&q,&f)&&f.sequence==i&&f.type==(i%4==1?3:8));
 memset(&f,0,sizeof(f));f.type=8;f.size=8;f.data[0]=f.data[2]=1;assert(valid_received_frame(&f));
 f.data[1]=1;assert(valid_received_frame(&f));f.data[1]=2;assert(!valid_received_frame(&f));
 f.data[1]=0;f.data[2]=0;assert(!valid_received_frame(&f));f.data[2]=1;f.size=7;assert(!valid_received_frame(&f));
 playback_stats_self_test();
 puts("Audio bridge parser, profile status, reader clock telemetry and bounded queues: PASS");return 0;
}
