#include <stdint.h>
#include <stdlib.h>

#include "lwip/sys.h"

#ifdef _WIN32
// Has to come before the header below.
#include <windows.h>

#include <ntsecapi.h>

u32_t sys_now(void) { return (u32_t)GetTickCount64(); }

uint32_t roommate_lwip_rand(void) {
  uint32_t out = 0;
  RtlGenRandom(&out, sizeof(out));
  return out;
}
#else
#include <time.h>

u32_t sys_now(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (u32_t)((uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u);
}

uint32_t roommate_lwip_rand(void) { return arc4random(); }
#endif
