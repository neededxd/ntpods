// SPDX-License-Identifier: GPL-3.0-only
// Compile the actual HCI implementation unchanged in the offline test, adding
// only access to seed its initial state without a physical Bluetooth controller.
#include "../deps/btstack/src/hci.c"

hci_stack_t *shutdown_test_hci_stack(void) { return hci_stack; }
