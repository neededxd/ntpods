// SPDX-License-Identifier: GPL-3.0-only
// CYW20820 HCI UART baud command matches BlueKitchen's BCM chipset driver.
#include "if820_chipset.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static btstack_chipset_result_t no_firmware_script(uint8_t *command) {
    (void) command;
    // This result is important: BTstack must not run its post-PatchRAM reset.
    return BTSTACK_CHIPSET_NO_INIT_SCRIPT;
}

static void set_baudrate_command(uint32_t baudrate, uint8_t *command) {
    command[0] = 0x18;  // HCI vendor opcode 0xFC18
    command[1] = 0xFC;
    command[2] = 6;
    command[3] = 0;
    command[4] = 0;
    for (unsigned i = 0; i < 4; i++) command[5 + i] = (uint8_t)(baudrate >> (8 * i));
}

static const btstack_chipset_t chipset = {
    "Ezurio IF820 UART (no firmware download)",
    NULL,
    no_firmware_script,
    set_baudrate_command,
    NULL
};

const btstack_chipset_t *if820_chipset_instance(void) { return &chipset; }

int if820_chipset_self_test(void) {
    uint8_t command[12];
    memset(command, 0xA5, sizeof(command));
    const uint8_t expected[] = {0x18,0xFC,6,0,0,0xC0,0xC6,0x2D,0};
    chipset.set_baudrate_command(3000000, command);
    assert(memcmp(command, expected, sizeof(expected)) == 0);
    assert(command[9] == 0xA5);
    assert(chipset.next_command(command) == BTSTACK_CHIPSET_NO_INIT_SCRIPT);
    puts("IF820 baud command and no-download initialization: PASS");
    return 0;
}
