#ifndef TEST_FIRMWARE_STUBS_H
#define TEST_FIRMWARE_STUBS_H
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
typedef uint64_t absolute_time_t;
typedef unsigned int uint;
typedef struct { uint32_t bit_rate; } cdc_line_coding_t;
typedef struct { uint32_t fr, rsr, dr; } uart_hw_t;
typedef struct { uint32_t sof_rd; } usb_hw_t;
extern usb_hw_t *usb_hw;
enum { DCD_EVENT_BUS_RESET=1,DCD_EVENT_UNPLUGGED,DCD_EVENT_SUSPEND,DCD_EVENT_RESUME };
#define uart0 ((void *)1)
#define UART0_IRQ 0
#define GPIO_OUT 1
#define GPIO_IN 0
#define GPIO_FUNC_UART 2
#define GPIO_FUNC_SIO 5
#define UART_PARITY_NONE 0
absolute_time_t get_absolute_time(void);
uint32_t to_ms_since_boot(absolute_time_t value);
void sleep_ms(uint32_t ms);
uint32_t save_and_disable_interrupts(void);
void restore_interrupts(uint32_t value);
void gpio_init(uint pin);
void gpio_put(uint pin,bool value);
void gpio_set_dir(uint pin,bool output);
void gpio_set_function(uint pin,uint function);
void gpio_pull_up(uint pin);
void gpio_disable_pulls(uint pin);
void gpio_set_input_enabled(uint pin,bool enabled);
bool gpio_get(uint pin);
uint32_t gpio_get_all(void);
uart_hw_t *uart_get_hw(void *uart);
uint uart_init(void *uart,uint baud);
void uart_deinit(void *uart);
uint uart_set_baudrate(void *uart,uint baud);
void uart_set_format(void *uart,uint bits,uint stop,uint parity);
void uart_set_hw_flow(void *uart,bool cts,bool rts);
void uart_set_fifo_enabled(void *uart,bool enabled);
void uart_set_irq_enables(void *uart,bool rx,bool tx);
void irq_set_exclusive_handler(uint irq,void (*handler)(void));
void irq_set_enabled(uint irq,bool enabled);
bool uart_is_readable(void *uart);
bool uart_is_writable(void *uart);
char uart_getc(void *uart);
void uart_putc_raw(void *uart,char value);
void reset_usb_boot(uint32_t mask,uint32_t disable);
void tight_loop_contents(void);
void watchdog_enable(uint32_t delay_ms,bool pause_on_debug);
void watchdog_update(void);
void watchdog_reboot(uint32_t pc,uint32_t sp,uint32_t delay_ms);
bool tusb_init(void);
void tud_task(void);
bool tud_mounted(void);
bool tud_disconnect(void);
bool tud_cdc_n_connected(uint8_t itf);
uint32_t tud_cdc_n_available(uint8_t itf);
uint32_t tud_cdc_n_read(uint8_t itf,void *buffer,uint32_t len);
void tud_cdc_n_read_flush(uint8_t itf);
bool tud_cdc_n_write_clear(uint8_t itf);
uint32_t tud_cdc_n_write_available(uint8_t itf);
uint32_t tud_cdc_n_write(uint8_t itf,const void *buffer,uint32_t len);
uint32_t tud_cdc_n_write_flush(uint8_t itf);
// Only the UAC2 fields used by audio.c; layout matches the eight-byte requests.
typedef struct { uint8_t bmRequestType,bRequest; uint16_t wValue,wIndex,wLength; } tusb_control_request_t;
typedef struct { uint8_t bmRequestType,bRequest,bChannelNumber,bControlSelector,bInterface,bEntityID; uint16_t wLength; } audio_control_request_t;
typedef struct { uint8_t bCur; } audio_control_cur_1_t;
typedef struct { int16_t bCur; } audio_control_cur_2_t;
typedef struct { int32_t bCur; } audio_control_cur_4_t;
#define audio_control_range_2_n_t(n) struct { uint16_t wNumSubRanges; struct { int16_t bMin,bMax,bRes; } subrange[n]; }
#define audio_control_range_4_n_t(n) struct { uint16_t wNumSubRanges; struct { int32_t bMin,bMax,bRes; } subrange[n]; }
#define AUDIO_CS_CTRL_SAM_FREQ 1
#define AUDIO_CS_CTRL_CLK_VALID 2
#define AUDIO_CS_REQ_CUR 1
#define AUDIO_CS_REQ_RANGE 2
#define AUDIO_FU_CTRL_MUTE 1
#define AUDIO_FU_CTRL_VOLUME 2
#define tu_le16toh(value) (value)
#define tu_le32toh(value) (value)
#define tu_htole16(value) (value)
#define tu_htole32(value) (value)
uint16_t tud_audio_read(void *data,uint16_t len);
uint16_t tud_audio_write(const void *data,uint16_t len);
bool tud_audio_buffer_and_schedule_control_xfer(uint8_t port,const tusb_control_request_t *req,const void *data,uint16_t len);
#endif
