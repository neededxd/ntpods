// SPDX-License-Identifier: MIT
// Vela IF820: UART0 pins 0/1/2/3; CYW20820 nRESET pin 13.
// Native USB Audio + two CDC interfaces use only Microsoft's inbox drivers.
#include <string.h>
#include "pico/stdlib.h"
#include "pico/bootrom.h"
#include "hardware/uart.h"
#include "hardware/irq.h"
#include "hardware/sync.h"
#include "hardware/watchdog.h"
#include "hardware/structs/usb.h"
#include "tusb.h"
#include "device/dcd.h"
#include "bridge.h"
#include "usb_recovery.h"

#define HCI_UART uart0
#define HCI_RX_SIZE 8192u
static uint8_t hci_rx[HCI_RX_SIZE], hci_tx[512];
static volatile uint32_t hci_read, hci_write, hci_overrun;
static volatile uint32_t hci_rx_total;
static uint32_t hci_tx_total;
static uint16_t hci_tx_read,hci_tx_len;
static uint32_t hci_baud=3000000;
static bool hci_open,pcm_open;
static uint8_t radio_phase;
static uint32_t boot_deadline;
static bool boot_pending,state_pending=true;
static uint32_t frame_sequence,last_state;
static uint8_t input[FRAME_MAX_PAYLOAD+12];
static uint16_t input_count,input_target=12;
static uint32_t input_last;
// Opt-in is tied to this CDC session and a short host heartbeat lease. An old
// standalone host never sends CONTROL, so it retains the existing USB gain.
#define GAIN_LEASE_MS 2500u
static bool gain_active,gain_status_pending=true;
static uint32_t gain_refreshed,gain_nonce,last_gain_status;
static volatile usb_recovery usb_recovery_state;
static volatile bool usb_configuration_pending;

static uint32_t milliseconds(void) { return to_ms_since_boot(get_absolute_time()); }
static bool elapsed(uint32_t now,uint32_t target) { return (int32_t)(now-target)>=0; }
static uint16_t usb_frame_number(void) { return (uint16_t)(usb_hw->sof_rd&0x7ffu); }
static void valid_host_protocol(void) {
    uint32_t flags=save_and_disable_interrupts();
    usb_recovery_arm(&usb_recovery_state,milliseconds(),usb_frame_number());
    restore_interrupts(flags);
}
// TinyUSB calls this when queueing events, including in the USB IRQ. Capture
// time here so a suspend+resume between main-loop polls cannot disappear.
// All other events (including ordinary transfers) take the constant-time return.
void tud_event_hook_cb(uint8_t rhport,uint32_t eventid,bool in_isr) {
    (void)rhport;(void)in_isr;
    if (eventid!=DCD_EVENT_SUSPEND && eventid!=DCD_EVENT_RESUME &&
        eventid!=DCD_EVENT_BUS_RESET && eventid!=DCD_EVENT_UNPLUGGED) return;
    uint32_t flags=save_and_disable_interrupts();
    if (eventid==DCD_EVENT_SUSPEND) usb_recovery_suspend(&usb_recovery_state,milliseconds(),usb_frame_number());
    else if (eventid==DCD_EVENT_RESUME) usb_recovery_resume(&usb_recovery_state,milliseconds());
    else {
        usb_recovery_boundary(&usb_recovery_state,milliseconds(),eventid==DCD_EVENT_BUS_RESET);
        if (eventid==DCD_EVENT_BUS_RESET) usb_configuration_pending=true;
    }
    restore_interrupts(flags);
}
static void reset_gain_control(void) {
    gain_active=false; gain_refreshed=0; gain_nonce=0;
    audio_set_gain_bypass(false);
    gain_status_pending=true;
}
static void receive_gain_control(const uint8_t *data,uint16_t len) {
    if (!tud_cdc_n_connected(1) || len!=8 || data[0]!=1 || data[1]>1 || data[2]!=0 || data[3]!=0) return;
    valid_host_protocol();
    gain_active=data[1]!=0;
    gain_nonce=(uint32_t)data[4]|((uint32_t)data[5]<<8)|((uint32_t)data[6]<<16)|((uint32_t)data[7]<<24);
    if (gain_active) gain_refreshed=milliseconds();
    audio_set_gain_bypass(gain_active);
    gain_status_pending=true;
}
static void uart_rx_irq(void) {
    while (uart_is_readable(HCI_UART)) {
        uint8_t value=(uint8_t)uart_getc(HCI_UART);
        hci_rx_total++;
        if (hci_write-hci_read < HCI_RX_SIZE) hci_rx[(hci_write++)&(HCI_RX_SIZE-1)]=value;
        else hci_overrun++;
    }
    // RTS is active-low. Leave generous room for bytes already in flight.
    gpio_put(3,hci_write-hci_read > HCI_RX_SIZE-1024);
}
static void set_hci_open(bool open) {
    // DTR controls the UART, as in the factory probe. Radio reset is performed
    // once at boot with both UARTs floating; serial enumeration must not reset it.
    uart_set_irq_enables(HCI_UART,false,false);
    for (unsigned pin=0;pin<4;pin++) {
        gpio_set_function(pin,GPIO_FUNC_SIO); gpio_set_dir(pin,GPIO_IN); gpio_pull_up(pin);
    }
    // A Windows serial enumerator may have left bytes in the UART TX FIFO.
    // Clear both FIFOs before starting a new host UART session.
    uart_deinit(HCI_UART);
    uart_init(HCI_UART,hci_baud);
    uart_set_format(HCI_UART,8,1,UART_PARITY_NONE);
    uart_set_hw_flow(HCI_UART,true,false);
    uart_set_fifo_enabled(HCI_UART,true);
    uint32_t flags=save_and_disable_interrupts();
    while (uart_is_readable(HCI_UART)) (void)uart_getc(HCI_UART);
    hci_read=hci_write=0; hci_tx_read=hci_tx_len=0;
    hci_rx_total=hci_tx_total=0;
    restore_interrupts(flags);
    tud_cdc_n_read_flush(0);
    tud_cdc_n_write_clear(0);
    if (open) {
        gpio_set_function(0,GPIO_FUNC_UART); gpio_set_function(1,GPIO_FUNC_UART); gpio_set_function(2,GPIO_FUNC_UART);
        gpio_put(3,0); gpio_set_dir(3,GPIO_OUT);
        while (uart_is_readable(HCI_UART)) (void)uart_getc(HCI_UART);
        uart_set_irq_enables(HCI_UART,true,false);
        radio_phase=4;
    } else radio_phase=0;
}
void tud_cdc_line_state_cb(uint8_t itf,bool dtr,bool rts) {
    (void)rts;
    if (itf==0 && hci_open!=dtr) { hci_open=dtr; set_hci_open(dtr); }
    if (itf==1 && pcm_open!=dtr) {
        pcm_open=dtr;
        input_count=0; input_target=12; reset_gain_control(); audio_reset(); state_pending=true;
        // Neither partial commands nor old status/PCM may cross CDC sessions.
        tud_cdc_n_read_flush(1); tud_cdc_n_write_clear(1);
    }
}
void tud_cdc_line_coding_cb(uint8_t itf,const cdc_line_coding_t *coding) {
    if (itf==0 && coding->bit_rate>=9600 && coding->bit_rate<=3000000) {
        hci_baud=coding->bit_rate;
        if (hci_open) uart_set_baudrate(HCI_UART,hci_baud);
    }
    // Explicit recovery path on PCM port; the audio host always uses 3 Mbaud.
    if (itf==1 && coding->bit_rate==1200) { boot_pending=true; boot_deadline=milliseconds()+150; }
}
static void usb_configuration_boundary(bool mounted) {
    uint32_t flags=save_and_disable_interrupts();
    usb_recovery_boundary(&usb_recovery_state,milliseconds(),mounted);
    usb_configuration_pending=false;
    restore_interrupts(flags);
    hci_open=false; pcm_open=false; set_hci_open(false); reset_gain_control(); audio_reset_configuration();
    input_count=0; input_target=12; state_pending=true;
}
void tud_umount_cb(void) { usb_configuration_boundary(false); }
void tud_mount_cb(void) {
    // BUS_RESET does not invoke TinyUSB's unmount callback. A new configuration
    // still needs fresh UART/CDC parser state before the host opens its ports.
    usb_configuration_boundary(true);
}
void bridge_state_changed(void) { state_pending=true; }
bool bridge_send(uint8_t type,const void *payload,uint16_t len) {
    if (len>FRAME_MAX_PAYLOAD || !tud_cdc_n_connected(1) || tud_cdc_n_write_available(1)<(uint32_t)(len+12)) return false;
    uint8_t header[12]={'N','T','P','D',type,0,(uint8_t)len,(uint8_t)(len>>8)};
    uint32_t seq=frame_sequence++;
    for (unsigned i=0;i<4;i++) header[8+i]=(uint8_t)(seq>>(8*i));
    tud_cdc_n_write(1,header,sizeof(header));
    if (len) tud_cdc_n_write(1,payload,len);
    return true;
}
static void receive_frame(void) {
    uint16_t len=(uint16_t)(input[6]|((uint16_t)input[7]<<8));
    if (input[5]!=0) return;
    if (input[4]==FRAME_MIC && (len&1)==0) audio_receive_mic(input+12,len);
    if (input[4]==FRAME_GET_STATE && len==0 && tud_cdc_n_connected(1)) {
        valid_host_protocol();state_pending=true;
    }
    if (input[4]==FRAME_GAIN_CONTROL) receive_gain_control(input+12,len);
}
static void pcm_poll(void) {
    uint32_t now=milliseconds();
    if (gain_active && (uint32_t)(now-gain_refreshed)>=GAIN_LEASE_MS) {
        gain_active=false; audio_set_gain_bypass(false); gain_status_pending=true;
    }
    // Recover if a host exits part-way through a packet.
    if (input_count && elapsed(now,input_last+1000)) { input_count=0; input_target=12; }
    unsigned budget=4096;
    while (budget && tud_cdc_n_available(1)) {
        uint8_t block[512];
        unsigned wanted=budget<sizeof(block)?budget:sizeof(block);
        unsigned got=tud_cdc_n_read(1,block,wanted);
        if (!got) break;
        budget-=got;
        input_last=now;
        for (unsigned offset=0;offset<got;offset++) {
        uint8_t value=block[offset];
        if (input_count<4 && value!=(uint8_t)"NTPD"[input_count]) {
            input_count=value=='N'?1:0; input_target=12;
            if (input_count) input[0]='N';
            continue;
        }
        input[input_count++]=value;
        if (input_count==12) {
            uint16_t len=(uint16_t)(input[6]|((uint16_t)input[7]<<8));
            if (len>FRAME_MAX_PAYLOAD || input[5]!=0) { input_count=0; input_target=12; continue; }
            input_target=(uint16_t)(12+len);
        }
        if (input_count==input_target) { receive_frame(); input_count=0; input_target=12; }
        }
    }
    // Send the mode boundary before any PCM produced in that mode. A full CDC
    // FIFO leaves this pending; rapid controls coalesce to the newest nonce.
    if (elapsed(now,last_gain_status+1000)) gain_status_pending=true;
    if (gain_status_pending) {
        uint8_t state[8]={1,gain_active?1:0,1,0};
        for (unsigned i=0;i<4;i++) state[4+i]=(uint8_t)(gain_nonce>>(8*i));
        if (bridge_send(FRAME_GAIN_STATUS,state,sizeof(state))) {
            gain_status_pending=false; last_gain_status=now;
        }
    }
    if (elapsed(now,last_state+1000)) state_pending=true;
    if (state_pending) {
        uint8_t state[4]; audio_state(state);
        if (bridge_send(FRAME_STATE,state,sizeof(state))) {
            state_pending=false; last_state=now;
            uint32_t stats[9]; audio_stats(&stats[0],&stats[1],&stats[3]); stats[2]=hci_overrun;
            stats[4]=radio_phase; stats[5]=gpio_get_all(); stats[6]=hci_tx_total;
            stats[7]=hci_rx_total; stats[8]=uart_get_hw(HCI_UART)->fr;
            bridge_send(FRAME_STATS,stats,sizeof(stats));
        }
    }
    if (!gain_status_pending) audio_send_pending();
    tud_cdc_n_write_flush(1);
}
static void hci_poll(void) {
    if (!hci_open || radio_phase!=4) return;
    if (hci_tx_read==hci_tx_len) {
        hci_tx_read=0;
        hci_tx_len=(uint16_t)tud_cdc_n_read(0,hci_tx,sizeof(hci_tx));
    }
    unsigned tx_budget=64;
    while (tx_budget-- && hci_tx_read<hci_tx_len && uart_is_writable(HCI_UART)) { uart_putc_raw(HCI_UART,hci_tx[hci_tx_read++]); hci_tx_total++; }
    uint32_t available=hci_write-hci_read;
    uint32_t room=tud_cdc_n_write_available(0);
    uint32_t continuous=HCI_RX_SIZE-(hci_read&(HCI_RX_SIZE-1));
    uint32_t n=available<room?available:room;
    if (n>continuous) n=continuous;
    if (n) hci_read+=tud_cdc_n_write(0,hci_rx+(hci_read&(HCI_RX_SIZE-1)),n);
    gpio_put(3,hci_write-hci_read > HCI_RX_SIZE-1024);
    tud_cdc_n_write_flush(0);
}
static void firmware_poll(void) {
    tud_task();
    uint32_t now=milliseconds();
    // An explicit firmware update always wins over automatic application reboot.
    if (boot_pending) {
        if (elapsed(now,boot_deadline)) reset_usb_boot(0,0);
        watchdog_update();return;
    }
    // A bus reset need not reach SET_CONFIGURATION (for example a failed wake
    // enumeration). Clear stale interface flags in main context either way.
    // mount already clears this flag, preserving any later SET_INTERFACE event
    // handled within the same tud_task call.
    if (usb_configuration_pending) usb_configuration_boundary(false);
    // Consume a new host handshake before evaluating an expired wake grace.
    // After detach commitment no bridge/audio work is performed.
    if (!usb_recovery_state.phase) { hci_poll();pcm_poll(); }
    now=milliseconds();
    uint32_t flags=save_and_disable_interrupts();
    if (usb_recovery_needs_sample(&usb_recovery_state,now))
        usb_recovery_sample(&usb_recovery_state,now,usb_frame_number(),tud_mounted());
    usb_recovery_action action=usb_recovery_poll(&usb_recovery_state,now);
    restore_interrupts(flags);
    if (action==USB_RECOVERY_DETACH) {
        // Wait until wake, then show a real disconnect to Windows. Stop HCI IRQ
        // work before detaching; the normal boot path also resets the radio.
        uart_set_irq_enables(HCI_UART,false,false);
        if (hci_open) gpio_put(3,1);
        tud_disconnect();watchdog_update();return;
    }
    if (action==USB_RECOVERY_DETACHED_WAIT) { watchdog_update();return; }
    if (action==USB_RECOVERY_REBOOT) { watchdog_reboot(0,0,1);return; }
    if (action==USB_RECOVERY_REBOOT_WAIT) return; // do not extend the 1 ms reset
    // Feed only after every main-loop stage completes. USB suspend is harmless
    // when the loop still runs; a genuinely blocked stage resets within 8 s.
    watchdog_update();
}
int main(void) {
    // The unused peripheral UART is also wired to the module: do not leave
    // RP2040 reset pull-downs asserting any of its inputs at radio startup.
    for (unsigned pin=0;pin<8;pin++) { gpio_init(pin); gpio_pull_up(pin); }
    // Unused radio-linked GPIOs must be high impedance, as in Ezurio's probe.
    for (unsigned pin=16;pin<=28;pin++) {
        if (pin>=22 && pin<=24) continue;
        gpio_init(pin); gpio_disable_pulls(pin); gpio_set_input_enabled(pin,false);
    }
    gpio_init(12); gpio_pull_up(12);
    gpio_init(13); gpio_set_dir(13,GPIO_OUT); gpio_put(13,0);
    sleep_ms(1000);
    gpio_pull_up(13); gpio_set_dir(13,GPIO_IN);
    sleep_ms(1000);
    uart_init(HCI_UART,hci_baud);
    irq_set_exclusive_handler(UART0_IRQ,uart_rx_irq); irq_set_enabled(UART0_IRQ,true);
    uart_set_irq_enables(HCI_UART,true,false);
    tusb_init();
    watchdog_enable(USB_MAIN_WATCHDOG_MS,false);
    while (true) {
        firmware_poll();tight_loop_contents();
    }
}
