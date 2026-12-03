// Tests the actual firmware parser; hardware is mocked and no USB is opened.
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#define main firmware_entry_point
#include "../firmware/main.c"
#undef main

static uint8_t incoming[8192];
static size_t incoming_count,incoming_read;
static uint32_t simulated_ms=10000;
static uint8_t received[FRAME_MAX_PAYLOAD];
static uint16_t received_length;
static unsigned received_count;
static bool pcm_connected=true,bypass_applied;
static uint32_t write_room;
static uint8_t outgoing[8192];
static size_t outgoing_count;
static unsigned playback_sends,gain_transitions;
static unsigned watchdog_feeds,normal_reboots,usb_detaches,bootsel_calls;
static unsigned configuration_resets;
static usb_hw_t usb_registers;
usb_hw_t *usb_hw=&usb_registers;
static bool usb_mounted=true;

absolute_time_t get_absolute_time(void) { return simulated_ms; }
uint32_t to_ms_since_boot(absolute_time_t value) { return (uint32_t)value; }
void sleep_ms(uint32_t ms) { simulated_ms+=ms; }
uint32_t save_and_disable_interrupts(void) { return 0; }
void restore_interrupts(uint32_t value) { (void)value; }
void gpio_init(uint pin) { (void)pin; }
void gpio_put(uint pin,bool value) { (void)pin;(void)value; }
void gpio_set_dir(uint pin,bool output) { (void)pin;(void)output; }
void gpio_set_function(uint pin,uint function) { (void)pin;(void)function; }
void gpio_pull_up(uint pin) { (void)pin; }
void gpio_disable_pulls(uint pin) { (void)pin; }
void gpio_set_input_enabled(uint pin,bool enabled) { (void)pin;(void)enabled; }
bool gpio_get(uint pin) { (void)pin;return false; }
uint32_t gpio_get_all(void) { return 0; }
uart_hw_t *uart_get_hw(void *uart) { static uart_hw_t hardware; (void)uart;return &hardware; }
uint uart_init(void *uart,uint baud) { (void)uart;return baud; }
void uart_deinit(void *uart) { (void)uart; }
uint uart_set_baudrate(void *uart,uint baud) { (void)uart;return baud; }
void uart_set_format(void *uart,uint bits,uint stop,uint parity) { (void)uart;(void)bits;(void)stop;(void)parity; }
void uart_set_hw_flow(void *uart,bool cts,bool rts) { (void)uart;(void)cts;(void)rts; }
void uart_set_fifo_enabled(void *uart,bool enabled) { (void)uart;(void)enabled; }
void uart_set_irq_enables(void *uart,bool rx,bool tx) { (void)uart;(void)rx;(void)tx; }
void irq_set_exclusive_handler(uint irq,void (*handler)(void)) { (void)irq;(void)handler; }
void irq_set_enabled(uint irq,bool enabled) { (void)irq;(void)enabled; }
bool uart_is_readable(void *uart) { (void)uart;return false; }
bool uart_is_writable(void *uart) { (void)uart;return true; }
char uart_getc(void *uart) { (void)uart;return 0; }
void uart_putc_raw(void *uart,char value) { (void)uart;(void)value; }
void reset_usb_boot(uint32_t mask,uint32_t disable) { (void)mask;(void)disable;bootsel_calls++; }
void tight_loop_contents(void) {}
void watchdog_enable(uint32_t delay_ms,bool pause_on_debug) { assert(delay_ms==8000&&!pause_on_debug); }
void watchdog_update(void) { watchdog_feeds++; }
void watchdog_reboot(uint32_t pc,uint32_t sp,uint32_t delay_ms) { assert(!pc&&!sp&&delay_ms==1);normal_reboots++; }
bool tusb_init(void) { return true; }
void tud_task(void) {}
bool tud_mounted(void) { return usb_mounted; }
bool tud_disconnect(void) { usb_detaches++;usb_mounted=false;return true; }
bool tud_cdc_n_connected(uint8_t itf) { return itf==1 && pcm_connected; }
uint32_t tud_cdc_n_available(uint8_t itf) { return itf==1?(uint32_t)(incoming_count-incoming_read):0; }
uint32_t tud_cdc_n_read(uint8_t itf,void *buffer,uint32_t len) {
    if (itf!=1) return 0;
    uint32_t n=(uint32_t)(incoming_count-incoming_read);
    if (n>len) n=len;
    memcpy(buffer,incoming+incoming_read,n);incoming_read+=n;return n;
}
void tud_cdc_n_read_flush(uint8_t itf) { if (itf==1) incoming_read=incoming_count; }
bool tud_cdc_n_write_clear(uint8_t itf) { if(itf==1) outgoing_count=0;return true; }
uint32_t tud_cdc_n_write_available(uint8_t itf) { (void)itf;return write_room; }
uint32_t tud_cdc_n_write(uint8_t itf,const void *buffer,uint32_t len) {
    assert(itf==1 && len<=write_room && outgoing_count+len<=sizeof(outgoing));
    memcpy(outgoing+outgoing_count,buffer,len);outgoing_count+=len;write_room-=len;return len;
}
uint32_t tud_cdc_n_write_flush(uint8_t itf) { (void)itf;return 0; }
void audio_reset(void) {}
void audio_reset_configuration(void) { configuration_resets++; }
void audio_set_gain_bypass(bool enabled) { if(bypass_applied!=enabled)gain_transitions++;bypass_applied=enabled; }
void audio_state(uint8_t state[4]) { memset(state,0,4); }
void audio_stats(uint32_t *under,uint32_t *pd,uint32_t *md) { *under=*pd=*md=0; }
void audio_send_pending(void) { playback_sends++; }
void audio_receive_mic(const uint8_t *data,uint16_t len) {
    assert(len<=FRAME_MAX_PAYLOAD && (len&1)==0);
    memcpy(received,data,len);received_length=len;received_count++;
}

static void feed(const uint8_t *data,size_t len) {
    assert(len<=sizeof(incoming));
    memcpy(incoming,data,len);incoming_count=len;incoming_read=0;
    do {
        pcm_poll();
        assert(input_count<sizeof(input));
        assert(input_target>=12 && input_target<=sizeof(input));
    } while(incoming_read<incoming_count);
}
static void clear_parser(void) {
    input_count=0;input_target=12;received_count=0;received_length=0;
}
static void header(uint8_t *buffer,uint8_t type,uint16_t len) {
    memset(buffer,0,12);memcpy(buffer,"NTPD",4);buffer[4]=type;
    buffer[6]=(uint8_t)len;buffer[7]=(uint8_t)(len>>8);
}
static void gain_command(uint8_t frame[20],uint8_t mode,uint32_t nonce) {
    header(frame,FRAME_GAIN_CONTROL,8);frame[12]=1;frame[13]=mode;frame[14]=frame[15]=0;
    for(unsigned i=0;i<4;i++)frame[16+i]=(uint8_t)(nonce>>(8*i));
}
static void test_gain_control(void) {
    uint8_t frame[21];
    clear_parser();reset_gain_control();
    assert(!gain_active && !bypass_applied);
    write_room=0;gain_command(frame,1,0x12345678);feed(frame,20);
    assert(gain_active && bypass_applied && gain_status_pending && gain_nonce==0x12345678);
    uint32_t refreshed=gain_refreshed;
    unsigned attempts=playback_sends,transitions=gain_transitions;
    pcm_poll();assert(gain_status_pending && playback_sends==attempts);
    write_room=20;outgoing_count=0;pcm_poll();
    const uint8_t expected[]={1,1,1,0,0x78,0x56,0x34,0x12};
    assert(!gain_status_pending && outgoing_count==20 && outgoing[4]==FRAME_GAIN_STATUS);
    assert(memcmp(outgoing+12,expected,8)==0 && playback_sends==attempts+1);
    // Heartbeats renew the lease without flushing PCM or toggling gain.
    simulated_ms+=1000;gain_command(frame,1,77);feed(frame,20);
    assert(gain_refreshed==simulated_ms && gain_refreshed!=refreshed && gain_transitions==transitions);
    refreshed=gain_refreshed;
    simulated_ms+=1000;
    // Every payload field and the exact length are validated before renewal.
    for(unsigned field=0;field<4;field++) {
        gain_command(frame,1,88);frame[12+field]=field<2?2:1;feed(frame,20);
        assert(gain_refreshed==refreshed && gain_nonce==77);
    }
    gain_command(frame,1,88);frame[6]=7;feed(frame,19);
    gain_command(frame,1,88);frame[6]=9;frame[20]=0;feed(frame,21);
    assert(gain_refreshed==refreshed && gain_nonce==77);
    simulated_ms=refreshed+2499;pcm_poll();assert(gain_active);
    simulated_ms++;pcm_poll();assert(!gain_active && !bypass_applied && gain_status_pending);
    write_room=20;outgoing_count=0;pcm_poll();assert(outgoing[13]==0 && outgoing[16]==77);
    // Periodic capability/status is emitted even for legacy hosts.
    simulated_ms+=1000;write_room=20;outgoing_count=0;pcm_poll();assert(outgoing_count==20 && outgoing[14]==1);
    simulated_ms=UINT32_MAX-100;gain_command(frame,1,99);feed(frame,20);
    simulated_ms+=2499;pcm_poll();assert(gain_active);
    simulated_ms++;pcm_poll();assert(!gain_active);
    gain_command(frame,1,100);feed(frame,20);assert(gain_active);
    gain_command(frame,0,101);feed(frame,20);assert(!gain_active && gain_nonce==101);
    // CDC session boundaries and USB unmount always return to legacy gain.
    pcm_open=false;tud_cdc_line_state_cb(1,true,false);
    gain_command(frame,1,102);feed(frame,20);assert(gain_active);
    tud_cdc_line_state_cb(1,true,true);assert(gain_active); // RTS alone is not a new session.
    tud_cdc_line_state_cb(1,false,false);assert(!gain_active && gain_nonce==0);
    pcm_connected=false;gain_command(frame,1,103);feed(frame,20);assert(!gain_active);
    pcm_connected=true;tud_cdc_line_state_cb(1,true,false);
    gain_command(frame,1,104);feed(frame,20);tud_umount_cb();assert(!gain_active && !bypass_applied);
    write_room=0;
}

static void test_usb_recovery_wiring(void) {
    uint8_t frame[20];clear_parser();write_room=0;
    usb_recovery_state=(usb_recovery){0};usb_mounted=true;pcm_connected=true;
    // Mic samples, DTR and invalid protocol controls cannot arm reboot policy.
    header(frame,FRAME_MIC,2);feed(frame,14);assert(!usb_recovery_state.armed);
    tud_cdc_line_state_cb(1,true,false);assert(!usb_recovery_state.armed);
    gain_command(frame,2,1);feed(frame,20);assert(!usb_recovery_state.armed);
    header(frame,FRAME_GET_STATE,1);feed(frame,13);assert(!usb_recovery_state.armed);
    header(frame,FRAME_GET_STATE,0);pcm_connected=false;feed(frame,12);assert(!usb_recovery_state.armed);
    pcm_connected=true;feed(frame,12);assert(usb_recovery_state.armed);
    usb_recovery_state=(usb_recovery){0};gain_command(frame,0,2);feed(frame,20);assert(usb_recovery_state.armed);

    // Use real firmware event hook timestamps, even with no poll between events.
    simulated_ms=20000;usb_hw->sof_rd=20;tud_event_hook_cb(0,DCD_EVENT_SUSPEND,true);
    simulated_ms+=4000;tud_event_hook_cb(0,DCD_EVENT_RESUME,true);
    firmware_poll();assert(!usb_detaches); // allow a fresh host handshake first
    simulated_ms+=USB_RECOVERY_HEALTH_GRACE_MS;
    unsigned feeds=watchdog_feeds,sends=playback_sends;
    firmware_poll();assert(usb_detaches==1&&!normal_reboots&&watchdog_feeds==feeds+1);
    assert(playback_sends==sends); // no audio/HCI poll after detach commitment
    simulated_ms+=399;firmware_poll();assert(normal_reboots==0);
    simulated_ms++;firmware_poll();assert(normal_reboots==1&&!bootsel_calls);
    feeds=watchdog_feeds;firmware_poll();assert(normal_reboots==1&&watchdog_feeds==feeds);

    // Hardware restart clears policy. No repeated reboot without new evidence.
    usb_recovery_state=(usb_recovery){0};usb_mounted=true;
    simulated_ms+=100000;firmware_poll();assert(usb_detaches==1&&normal_reboots==1);
    assert(watchdog_feeds==feeds+1);

    // A bus reset/mount keeps qualified evidence until a valid new handshake,
    // while clearing stale protocol state for the fresh configuration.
    header(frame,FRAME_GET_STATE,0);feed(frame,12);
    tud_event_hook_cb(0,DCD_EVENT_SUSPEND,true);simulated_ms+=5000;
    unsigned resets=configuration_resets;
    tud_event_hook_cb(0,DCD_EVENT_BUS_RESET,true);firmware_poll();
    assert(configuration_resets==resets+1&&!usb_configuration_pending);
    tud_mount_cb();
    tud_event_hook_cb(0,DCD_EVENT_RESUME,true);firmware_poll();
    assert(!usb_recovery_state.armed&&usb_recovery_state.qualified&&usb_detaches==1&&input_count==0);
    feed(frame,12);assert(usb_recovery_state.armed&&!usb_recovery_state.qualified);
    simulated_ms+=10;usb_hw->sof_rd++;firmware_poll();assert(usb_detaches==1);

    // Firmware update requests keep their existing BOOTSEL path and win over
    // simultaneously latched automatic normal-reboot evidence.
    tud_event_hook_cb(0,DCD_EVENT_SUSPEND,true);simulated_ms+=5000;
    tud_event_hook_cb(0,DCD_EVENT_RESUME,true);
    cdc_line_coding_t coding={1200};tud_cdc_line_coding_cb(1,&coding);
    firmware_poll();assert(usb_detaches==1&&!bootsel_calls);
    simulated_ms+=150;firmware_poll();assert(bootsel_calls==1&&normal_reboots==1);
    boot_pending=false;usb_recovery_state=(usb_recovery){0};
    puts("Firmware USB recovery wiring: valid protocol only, IRQ event stamps, health grace, detach delay, watchdog feed, normal reset, mount cleanup and BOOTSEL precedence PASS");
}

int main(void) {
    test_gain_control();
    test_usb_recovery_wiring();
    uint8_t frame[FRAME_MAX_PAYLOAD+12];
    header(frame,FRAME_MIC,4);frame[12]=1;frame[13]=2;frame[14]=3;frame[15]=4;
    clear_parser();
    for(size_t i=0;i<16;i++) feed(frame+i,1);
    assert(received_count==1 && received_length==4 && memcmp(received,frame+12,4)==0);
    clear_parser();
    const uint8_t garbage[]={'x','N','N','T','x','N'};
    feed(garbage,sizeof(garbage));feed(frame,sizeof(frame[0])*16);
    assert(received_count==1);
    clear_parser();
    header(frame,FRAME_MIC,FRAME_MAX_PAYLOAD);
    for(unsigned i=0;i<FRAME_MAX_PAYLOAD;i++)frame[12+i]=(uint8_t)i;
    feed(frame,sizeof(frame));
    assert(received_count==1 && received_length==FRAME_MAX_PAYLOAD && memcmp(received,frame+12,FRAME_MAX_PAYLOAD)==0);
    clear_parser();
    header(frame,FRAME_MIC,4097);feed(frame,12);assert(received_count==0 && input_count==0);
    header(frame,FRAME_MIC,65535);feed(frame,12);assert(received_count==0 && input_count==0);
    header(frame,FRAME_MIC,4);frame[5]=1;feed(frame,16);assert(received_count==0);
    header(frame,FRAME_MIC,3);feed(frame,15);assert(received_count==0);
    header(frame,99,4);feed(frame,16);assert(received_count==0);
    header(frame,FRAME_MIC,4);feed(frame,14);assert(received_count==0);
    simulated_ms+=1001;feed(frame,16);assert(received_count==1);
    // Exercise random input, including near-valid oversized headers, with the
    // production parser; assertions check parser invariants after each batch.
    uint32_t random=0x13579bdf;
    for(unsigned iteration=0;iteration<20000;iteration++) {
        size_t len=(random%2048)+1;
        for(size_t i=0;i<len;i++) { random=random*1664525u+1013904223u;incoming[i]=(uint8_t)(random>>24); }
        if((iteration%4)==0 && len>=12)memcpy(incoming,"NTPD",4);
        feed(incoming,len);
    }
    simulated_ms+=1001;header(frame,FRAME_MIC,4);unsigned prior=received_count;feed(frame,16);
    assert(received_count==prior+1);
    puts("Firmware framing tests passed: fragmentation, resync, 4096-byte payload, invalid headers, timeout, 20,000 fuzz batches.");
    return 0;
}
