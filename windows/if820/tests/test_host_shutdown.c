// SPDX-License-Identifier: GPL-3.0-only
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "host_shutdown.h"
#include "btstack_memory.h"
#include "btstack_event.h"
#include "btstack_run_loop_windows.h"
#include "hci.h"

hci_stack_t *shutdown_test_hci_stack(void);

#define CHECK(condition) do { if (!(condition)) { \
    fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #condition); exit(1); \
} } while (0)

// Exercise the production shutdown helper against real BTstack HALTING/OFF
// state handling and the host Windows run loop, with no serial port or radio.
static host_shutdown_t shutdown_state;
static btstack_timer_source_t poll_timer, reply_timer;
static btstack_packet_callback_registration_t events;
static void (*receive_packet)(uint8_t, uint8_t *, uint16_t);
static bool answer_disconnect, remove_watchdog, timed_out;
static bool peer_enabled, media_enabled, controls_enabled;
static unsigned stop_calls, power_calls, finish_calls, close_calls, disconnect_commands;
static char order[32];
static unsigned order_used;

static void record(char operation) {
    CHECK(order_used + 1 < sizeof(order));
    order[order_used++] = operation;
    order[order_used] = 0;
}
static void stop_work(void) {
    ++stop_calls;
    peer_enabled = media_enabled = controls_enabled = false;
    record('S');
}
static void power_off(void) {
    ++power_calls;
    CHECK(!peer_enabled && !media_enabled && !controls_enabled);
    record('P');
    hci_power_control(HCI_POWER_OFF);
    if (remove_watchdog) btstack_run_loop_remove_timer(&shutdown_test_hci_stack()->timeout);
}
static void finish(bool timeout) {
    ++finish_calls;
    timed_out = timeout;
    CHECK(!peer_enabled && !media_enabled && !controls_enabled);
    if (!timeout) CHECK(hci_get_state() == HCI_STATE_OFF);
    record('X');
    btstack_run_loop_trigger_exit();
    // Matches main.c: OFF can arrive from the last timer, after which the
    // Windows loop would otherwise wait forever on its idle event handles.
    btstack_run_loop_poll_data_sources_from_irq();
}
static const host_shutdown_ops_t ops = {stop_work, power_off, finish};

static void transport_init(const void *config) { (void)config; }
static int transport_open(void) { return 0; }
static int transport_close(void) { ++close_calls; record('C'); return 0; }
static void register_handler(void (*handler)(uint8_t, uint8_t *, uint16_t)) {
    receive_packet = handler;
}
static void disconnect_reply(btstack_timer_source_t *timer) {
    (void)timer;
    uint8_t status[] = {HCI_EVENT_COMMAND_STATUS, 4, 0, 1, 0x06, 0x04};
    uint8_t disconnected[] = {HCI_EVENT_DISCONNECTION_COMPLETE, 4, 0, 0x42, 0, 0x16};
    receive_packet(HCI_EVENT_PACKET, status, sizeof(status));
    receive_packet(HCI_EVENT_PACKET, disconnected, sizeof(disconnected));
}
static int send_packet(uint8_t type, uint8_t *packet, int size) {
    CHECK(type == HCI_COMMAND_DATA_PACKET && size >= 3);
    CHECK(little_endian_read_16(packet, 0) == 0x0406);
    ++disconnect_commands;
    record('D');
    if (answer_disconnect) {
        btstack_run_loop_set_timer_handler(&reply_timer, disconnect_reply);
        btstack_run_loop_set_timer(&reply_timer, 10);
        btstack_run_loop_add_timer(&reply_timer);
    }
    return 0;
}
static const hci_transport_t transport = {
    "offline shutdown fixture", transport_init, transport_open, transport_close,
    register_handler, NULL, send_packet, NULL, NULL, NULL
};

static void state_event(uint8_t type, uint16_t channel, uint8_t *packet, uint16_t size) {
    (void)channel; (void)size;
    if (type != HCI_EVENT_PACKET || hci_event_packet_get_type(packet) != BTSTACK_EVENT_STATE) return;
    host_shutdown_poll(&shutdown_state, btstack_run_loop_get_time_ms(),
                       btstack_event_state_get_state(packet) == HCI_STATE_OFF, &ops);
}
static void poll(btstack_timer_source_t *timer) {
    // Repeated EOF/quit/error observations must not reissue HCI_POWER_OFF and
    // accidentally remove BTstack's own HALTING watchdog on every 4 ms tick.
    host_shutdown_begin(&shutdown_state, btstack_run_loop_get_time_ms(), &ops);
    host_shutdown_poll(&shutdown_state, btstack_run_loop_get_time_ms(),
                       hci_get_state() == HCI_STATE_OFF, &ops);
    if (!shutdown_state.finished) {
        CHECK(finish_calls == 0);
        btstack_run_loop_set_timer(timer, 4);
        btstack_run_loop_add_timer(timer);
    }
}
static uint32_t run_case(HCI_STATE initial, bool responsive, bool broken_watchdog) {
    memset(&shutdown_state, 0, sizeof(shutdown_state));
    memset(&events, 0, sizeof(events));
    stop_calls = power_calls = finish_calls = close_calls = disconnect_commands = 0;
    order_used = 0; order[0] = 0;
    peer_enabled = media_enabled = controls_enabled = true;
    timed_out = false; answer_disconnect = responsive; remove_watchdog = broken_watchdog;
    hci_init(&transport, NULL);
    events.callback = state_event;
    hci_add_event_handler(&events);
    // Seed a completed startup/ACL fixture; all subsequent transitions and
    // disconnect commands are performed by unmodified production BTstack.
    shutdown_test_hci_stack()->state = initial;
    shutdown_test_hci_stack()->num_cmd_packets = 1;
    shutdown_test_hci_stack()->connectable = 0;
    shutdown_test_hci_stack()->discoverable = 0;
    if (initial == HCI_STATE_WORKING) {
        hci_connection_t *connection = btstack_memory_hci_connection_get();
        CHECK(connection != NULL);
        connection->state = OPEN;
        connection->address_type = BD_ADDR_TYPE_ACL;
        connection->con_handle = 0x42;
        btstack_linked_list_add(&shutdown_test_hci_stack()->connections, (btstack_linked_item_t *)connection);
    }
    uint32_t started = btstack_run_loop_get_time_ms();
    btstack_run_loop_set_timer_handler(&poll_timer, poll);
    btstack_run_loop_set_timer(&poll_timer, 1);
    btstack_run_loop_add_timer(&poll_timer);
    btstack_run_loop_execute();
    uint32_t elapsed = btstack_run_loop_get_time_ms() - started;
    CHECK(stop_calls == 1 && power_calls == 1 && finish_calls == 1);
    CHECK(shutdown_state.started && shutdown_state.finished);
    CHECK(elapsed < 2500);
    btstack_run_loop_remove_timer(&poll_timer);
    btstack_run_loop_remove_timer(&reply_timer);
    return elapsed;
}

int main(void) {
    btstack_memory_init();
    btstack_run_loop_init(btstack_run_loop_windows_get_instance());

    uint32_t elapsed = run_case(HCI_STATE_WORKING, true, false);
    CHECK(!timed_out && disconnect_commands == 1 && close_calls == 1);
    CHECK(!strcmp(order, "SPDCX"));
    CHECK(elapsed >= 50);
    hci_close();
    printf("Accepted ACL disconnect -> controller OFF before exit: PASS (%u ms)\n", elapsed);

    elapsed = run_case(HCI_STATE_WORKING, false, false);
    CHECK(!timed_out && disconnect_commands == 1 && close_calls == 1);
    CHECK(!strcmp(order, "SPDCX"));
    CHECK(elapsed >= 1000 && elapsed < HOST_SHUTDOWN_TIMEOUT_MS);
    hci_close();
    printf("Unresponsive controller -> BTstack HALTING watchdog preserved: PASS (%u ms)\n", elapsed);

    elapsed = run_case(HCI_STATE_WORKING, false, true);
    CHECK(timed_out && close_calls == 0 && disconnect_commands == 1);
    CHECK(!strcmp(order, "SPDX"));
    CHECK(elapsed >= HOST_SHUTDOWN_TIMEOUT_MS);
    hci_close();
    printf("Independent shutdown deadline: PASS (%u ms)\n", elapsed);

    run_case(HCI_STATE_INITIALIZING, false, false);
    CHECK(!timed_out && close_calls == 1 && disconnect_commands == 0);
    CHECK(!strcmp(order, "SPCX"));
    hci_close();
    puts("Startup failure -> synchronous OFF is handled: PASS");

    run_case(HCI_STATE_OFF, false, false);
    CHECK(!timed_out && disconnect_commands == 0);
    hci_close();
    puts("Already OFF and repeated shutdown requests: PASS");

    // A process can stay alive past the 32-bit clock rollover.
    host_shutdown_t rollover = {true, false, UINT32_MAX - 999u};
    unsigned before = finish_calls;
    host_shutdown_poll(&rollover, 499, false, &ops);
    CHECK(!rollover.finished && finish_calls == before);
    host_shutdown_poll(&rollover, 500, false, &ops);
    CHECK(rollover.finished && finish_calls == before + 1 && timed_out);
    puts("Shutdown clock rollover: PASS");
    return 0;
}
