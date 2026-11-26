#ifndef NTPODS_PICO_COMPAT_H
#define NTPODS_PICO_COMPAT_H
#include <Windows.h>
static inline void sleep_ms(unsigned ms) { Sleep(ms); }
static inline void sleep_us(unsigned us) { Sleep((us + 999) / 1000); }
#endif
