/* The monotonic clock (microseconds since an arbitrary start, the same in every process of a machine: macOS
 * CLOCK_UPTIME_RAW, Windows QueryPerformanceCounter, Linux CLOCK_MONOTONIC) and sleeping. */
#ifndef YR_OS_TIME_H
#define YR_OS_TIME_H

#include <stdint.h>

uint64_t yr_now_us(void);
void yr_sleep_us(uint64_t us);

#endif
