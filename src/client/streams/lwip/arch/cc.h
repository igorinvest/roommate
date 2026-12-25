#pragma once

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#ifdef __cplusplus
extern "C" {
#endif
uint32_t roommate_lwip_rand(void);
#ifdef __cplusplus
}
#endif

#define LWIP_RAND() roommate_lwip_rand()
#define LWIP_PLATFORM_DIAG(x) \
  do {                        \
  } while (0)
#define LWIP_PLATFORM_ASSERT(x)                     \
  do {                                              \
    fprintf(stderr, "lwip assertion: %s\n", (x)); \
    abort();                                        \
  } while (0)
#define LWIP_TIMEVAL_PRIVATE 0
