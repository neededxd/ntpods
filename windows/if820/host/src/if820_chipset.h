#ifndef NTPODS_IF820_CHIPSET_H
#define NTPODS_IF820_CHIPSET_H
#include "btstack_chipset.h"
/* Only negotiates the controller UART speed. Never downloads firmware. */
const btstack_chipset_t *if820_chipset_instance(void);
int if820_chipset_self_test(void);
#endif
